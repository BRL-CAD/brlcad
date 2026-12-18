/*                     G Q A _ A N A L Y Z E . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */
/** @file gqa.cpp
 * Invocation-local quantitative analysis and reporting engine.
 */

#include "common.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "bio.h"

#include "analyze.h"
#include "analyze/gqa.h"
#include "bn/mat.h"
#include "bn/tol.h"
#include "bv/plot3.h"
#include "bu/app.h"
#include "bu/datetime.h"
#include "bu/file.h"
#include "bu/hash.h"
#include "bu/malloc.h"
#include "bu/opt.h"
#include "bu/parallel.h"
#include "bu/path.h"
#include "bu/process.h"
#include "../libbg/RTree.h"
#include "raytrace.h"
#include "../libbu/json.hpp"

namespace {

static const size_t DEFAULT_CROFTON_RAYS = 100000;
static const size_t UNCERTAINTY_REPLICATES = 16;
static const size_t ADAPTIVE_PILOT_RAYS = 100000;
static const double MASS_RADIUS_REFERENCE_DENSITY_G_MM3 = 0.001;
static const size_t MAX_GRID_REFINEMENT_LEVELS = 20;
static const size_t DEFAULT_GRID_SAMPLES_PER_DIAGONAL = 128;
static const size_t GRID_PARALLEL_BATCH_RAYS = 16384;
static const size_t GRID_WORK_CHUNK_RAYS = 32;
static const size_t GRID_STABLE_INTERVALS = 2;
static const size_t BOX_STABILITY_BATCH_RAYS = 2000;
static const size_t BOX_DIRECTION_MIN_RAYS = 16;
static const double REPORT_CONFIDENCE = 0.95;
static const double ADAPTIVE_PLANNING_SAFETY_FACTOR = 2.0;
static const double ADAPTIVE_DEADLINE_UTILIZATION = 0.8;
static const double DEFAULT_CROFTON_TIME_MS = 60000.0;
static const double DEFAULT_GRID_TIME_MS = 60000.0;
static const double AUTOMATIC_TOLERANCE_STABILITY_SCALE = 0.1;
static const double AUTOMATIC_SMALL_MODEL_STABILITY_SCALE = 0.001;
static const double PROGRESS_INTERVAL_MS = 1000.0;
static const double DEFAULT_GRID_SPACING = 50.0; /* mm */
static const double DEFAULT_GRID_AZIMUTH_DEGREES = 35.0;
static const double DEFAULT_GRID_ELEVATION_DEGREES = 25.0;
static const double GRID_DEADLINE_UTILIZATION = 0.9;
static const double MIN_GRID_REFINEMENT_FACTOR = 1.05;
/* Deterministic, irrational increments decorrelate successive grid phases. */
static const double GRID_PHASE_U_INCREMENT = 0.6180339887498948482;
static const double GRID_PHASE_V_INCREMENT = 0.4142135623730950488;
static const double DEFAULT_ISSUE_TOLERANCE = 0.0; /* mm */
static const double CUBIC_MM_PER_CUBIC_CM = 1000.0;
static const double DEFAULT_PLOT_BINS_PER_DIAGONAL = 128.0;
static const double ADJACENT_AIR_PLOT_FRACTION = 0.25;
static const size_t REPRESENTATIVE_GLYPH_LINE_COUNT = 5;
static const char REPORT_TEMP_MARKER[] = ".gqa-tmp-";

enum Measure {
    VOLUME = 1,
    MASS = 2,
    AREA = 4,
    CENTROID = 8,
    MOMENTS = 16,
    BOUNDS = 32,
    VOLUME_CENTROID = 64
};
enum Check { OVERLAPS = 1, GAPS = 2, ADJACENT_AIR = 4, EXPOSED_AIR = 8 };
enum Sampler { GRID_AXIS, GRID_ROTATED, CROFTON };
enum PlotMode { PLOT_REPRESENTATIVE, PLOT_ALL };
enum GridStopReason {
    GRID_STOP_NONE,
    GRID_STOP_REFINEMENT_LIMIT,
    GRID_STOP_STABILITY,
    GRID_STOP_TIME,
    GRID_STOP_MAX_LEVELS
};

struct Options {
    int measures = 0;
    int checks = 0;
    Sampler sampler = GRID_AXIS;
    enum rt_crofton_sequence sequence = RT_CROFTON_SEQUENCE_DEFAULT;
    size_t rays = DEFAULT_CROFTON_RAYS;
    bool rays_set = false;
    double spacing = DEFAULT_GRID_SPACING;
    bool spacing_set = false;
    bool spacing_defaulted = false;
    double tolerance = DEFAULT_ISSUE_TOLERANCE;
    double stability = 0.0;
    bool stability_set = false;
    bool stability_defaulted = false;
    double time_ms = 0.0;
    bool time_set = false;
    bool time_defaulted = false;
    bool include_air = true;
    enum rt_crofton_line_domain line_domain = RT_CROFTON_DOMAIN_BOX;
    size_t refine_levels = 0;
    bool refine_set = false;
    uint64_t seed = 0;
    bool seed_set = false;
    double azimuth_degrees = DEFAULT_GRID_AZIMUTH_DEGREES;
    double elevation_degrees = DEFAULT_GRID_ELEVATION_DEGREES;
    bool azimuth_set = false;
    bool elevation_set = false;
    bool uncertainty = false;
    double relative_error = 0.0;
    std::map<std::string, double> absolute_error;
    bool accuracy_scope_all = false;
    std::string json_path;
    std::string invalid_path;
    std::string density_path;
    std::string plot_prefix;
    PlotMode plot_mode = PLOT_REPRESENTATIVE;
    bool plot_view = false;
    double plot_resolution = 0.0;
    std::vector<std::string> objects;
};

static const char * const PLOT_FILE_NAMES[
    ANALYZE_GQA_PLOT_CATEGORY_COUNT] = {
    "volume.plot3", "gaps.plot3", "overlaps.plot3", "adj_air.plot3",
    "exp_air.plot3"
};

static std::string
plot_file_path(const Options &opts, int category)
{
    return opts.plot_prefix + PLOT_FILE_NAMES[category];
}

struct Metric {
    double volume = 0.0;
    double mass = 0.0;
    double area = 0.0;
    std::array<double, 3> volume_origin = {{0.0, 0.0, 0.0}};
    std::array<double, 3> volume_center = {{0.0, 0.0, 0.0}};
    std::array<double, 3> origin = {{0.0, 0.0, 0.0}};
    std::array<double, 3> center = {{0.0, 0.0, 0.0}};
    std::array<double, 6> inertia = {{0.0, 0.0, 0.0, 0.0, 0.0, 0.0}};
    size_t hits = 0;
};

static void
add_parallel_axis(std::array<double, 6> &inertia, double mass,
    const std::array<double, 3> &offset)
{
    if (mass <= 0.0) return;
    for (size_t axis = 0; axis < offset.size(); axis++) {
	const size_t u = (axis + 1) % offset.size();
	const size_t v = (axis + 2) % offset.size();
	inertia[axis] += mass * (offset[u] * offset[u] + offset[v] * offset[v]);
    }
    inertia[3] -= mass * offset[X] * offset[Y];
    inertia[4] -= mass * offset[X] * offset[Z];
    inertia[5] -= mass * offset[Y] * offset[Z];
}

static std::array<double, 6>
inertia_about(const Metric &metric, const Metric &reference)
{
    std::array<double, 6> inertia = metric.inertia;
    if (reference.mass <= 0.0) {
	inertia.fill(std::numeric_limits<double>::quiet_NaN());
	return inertia;
    }
    std::array<double, 3> offset;
    for (size_t axis = 0; axis < offset.size(); axis++)
	offset[axis] = (metric.origin[axis] - reference.origin[axis]) +
	    (metric.center[axis] - reference.center[axis]);
    add_parallel_axis(inertia, metric.mass, offset);
    return inertia;
}

struct Issue {
    std::string type;
    std::string first;
    std::string second;
    long first_instance;
    long second_instance;
    int first_bit;
    int second_bit;
    double depth;
    std::array<double, 3> start;
    std::array<double, 3> end;
    std::array<double, 3> plot_end;
    std::array<double, 3> ray_origin;
    std::array<double, 3> ray_direction;
    size_t ray_id;
};

struct PlotSample {
    int category = ANALYZE_GQA_PLOT_VOLUME;
    int direction = 0;
    int first_bit = -1;
    int second_bit = -1;
    long first_instance = -1;
    long second_instance = -1;
    double severity = 0.0;
    std::array<double, 3> start = {{0.0, 0.0, 0.0}};
    std::array<double, 3> end = {{0.0, 0.0, 0.0}};
    std::array<double, 3> u = {{0.0, 0.0, 0.0}};
    std::array<double, 3> v = {{0.0, 0.0, 0.0}};
    double u_width = 0.0;
    double v_width = 0.0;
    size_t ray_id = 0;
    bool exact_footprint = false;
};

struct PlotKey {
    int category;
    int direction;
    int first_bit;
    int second_bit;
    long first_instance;
    long second_instance;
    int64_t x;
    int64_t y;
    int64_t z;

    bool operator<(const PlotKey &other) const
    {
	return std::tie(category, direction, first_bit, second_bit,
	    first_instance, second_instance, x, y, z) <
	    std::tie(other.category, other.direction, other.first_bit,
	    other.second_bit, other.first_instance, other.second_instance,
	    other.x, other.y, other.z);
    }
};

struct PlotRepresentative {
    PlotSample sample;
    uint64_t priority = 0;
};

struct OverlapCandidate {
    struct region *first;
    struct region *second;
    vect_t min;
    vect_t max;
    double volume;
};

struct CandidateResult {
    std::string first;
    std::string second;
    int first_bit = -1;
    int second_bit = -1;
    size_t allocated_rays = 0;
    size_t fired_rays = 0;
    size_t overlap_events = 0;
    double stability_mm = 0.0;
    bool stability_evaluated = false;
    bool stability_reached = false;
    bool calibration_reached = false;
    double volume_error = 0.0;
    double area_error = 0.0;
    std::array<size_t, 3> direction_rays = {{0, 0, 0}};
    double event_probability_upper_bound = 0.0;
    bool event_probability_bound_available = false;
};

struct GridPass {
    double spacing = 0.0;
    size_t ray_count = 0;
    double volume = 0.0;
    double mass = 0.0;
    double area = 0.0;
    std::array<double, 3> view_volume = {{0.0, 0.0, 0.0}};
    std::array<double, 3> phase_u = {{0.0, 0.0, 0.0}};
    std::array<double, 3> phase_v = {{0.0, 0.0, 0.0}};
    double directional_spread = 0.0;
    double refinement_stability = 0.0;
    bool refinement_evaluated = false;
    size_t stable_intervals = 0;
    double elapsed_time_ms = 0.0;
    Metric metric;
};

struct UncertaintyInterval {
    std::string metric;
    double estimate = 0.0;
    double half_width = 0.0;
    bool available = false;
    bool target_applies = false;
    double target_tolerance = 0.0;
    bool target_met = false;
};

struct CentroidUncertainty {
    std::string metric;
    std::array<double, 3> estimate = {{0.0, 0.0, 0.0}};
    double radius = 0.0;
    bool available = false;
    bool target_applies = false;
    double target_tolerance = 0.0;
    bool target_met = false;
};

struct SampleValues {
    struct Scalar {
        double estimate;
        bool observed;
    };
    struct Ratio {
        double numerator;
        double denominator;
        double offset;
    };
    std::map<std::string, Scalar> scalars;
    std::map<std::string, Ratio> ratios;
    std::map<std::string, Metric> inertia;
};

struct Run {
    Options opts;
    struct db_i *dbip = NULL;
    struct bu_vls *result = NULL;
    struct rt_i *rtip = NULL;
    struct analyze_densities *densities = NULL;
    std::map<const struct region *, Metric> regions;
    std::vector<Issue> issues;
    std::vector<nlohmann::json> invalid_rays;
    std::map<std::string, std::pair<size_t, size_t>> groups;
    std::set<std::string> bad_materials;
    std::map<const struct region *, double> region_densities;
    double model_volume = 0.0;
    double model_mass = 0.0;
    double model_area = 0.0;
    double view_volume[3] = {0.0, 0.0, 0.0};
    double view_mass[3] = {0.0, 0.0, 0.0};
    std::array<std::array<double, 3>, 3> grid_directions = {{{{1.0, 0.0, 0.0}},
        {{0.0, 1.0, 0.0}}, {{0.0, 0.0, 1.0}}}};
    point_t grid_min = VINIT_ZERO;
    point_t grid_max = VINIT_ZERO;
    size_t ray_id = 0;
    size_t accepted_rays = 0;
    double observed_stability = 0.0;
    bool observed_stability_evaluated = false;
    size_t invalid_partitions = 0;
    size_t rejected_rays = 0;
    Metric previous_crofton_metric;
    bool have_previous_crofton_metric = false;
    size_t overlap_candidate_count = 0;
    std::vector<CandidateResult> candidate_results;
    const struct region *active_candidate_first = NULL;
    const struct region *active_candidate_second = NULL;
    bool targeted_overlap = false;
    bool collect_box = false;
    point_t box_min = VINIT_ZERO;
    point_t box_max = VINIT_ZERO;
    double box_chord = 0.0;
    size_t box_crossings = 0;
    size_t box_rays = 0;
    double box_stability_mm = 0.0;
    bool box_stability_reached = false;
    bool box_calibration_reached = false;
    double box_exact_volume = 0.0;
    double box_exact_area = 0.0;
    double box_volume_error = 0.0;
    double box_area_error = 0.0;
    size_t candidate_overlap_events = 0;
    double overlap_miss_probability = 0.0;
    std::array<size_t, 3> box_direction_rays = {{0, 0, 0}};
    std::vector<GridPass> grid_passes;
    std::vector<UncertaintyInterval> uncertainty;
    std::vector<CentroidUncertainty> centroid_uncertainty;
    std::string accuracy_status;
    size_t pilot_rays = 0;
    size_t production_rays = 0;
    size_t unused_rays = 0;
    size_t forecast_production_rays = 0;
    size_t planned_production_rays = 0;
    double pilot_time_ms = 0.0;
    double production_time_ms = 0.0;
    double pilot_throughput_rays_per_second = 0.0;
    double elapsed_time_ms = 0.0;
    int64_t analysis_start_us = 0;
    int64_t deadline_us = 0;
    bool deadline_limited = false;
    bool deadline_hit = false;
    bool ray_limit_limited = false;
    enum rt_crofton_stop_reason crofton_stop_reason = RT_CROFTON_STOP_NONE;
    GridStopReason grid_stop_reason = GRID_STOP_NONE;
    size_t discarded_grid_rays = 0;
    analyze_gqa_progress_handler report_progress = NULL;
    void *progress_data = NULL;
    int64_t last_progress_us = 0;
    analyze_gqa_plot_handler report_plot = NULL;
    void *plot_data = NULL;
    std::vector<PlotSample> pending_plot_samples;
    std::map<PlotKey, PlotRepresentative> plot_representatives;
    std::map<PlotKey, PlotRepresentative> completed_plot_representatives;
    std::vector<analyze_gqa_plot_line> pending_plot_lines;
    std::array<FILE *, ANALYZE_GQA_PLOT_CATEGORY_COUNT> plot_files = {};
    std::array<std::string, ANALYZE_GQA_PLOT_CATEGORY_COUNT> plot_temporary_paths;
    double plot_bin_size = 0.0;
    size_t plotted_ray_extent = 0;
    int64_t last_plot_us = 0;
    bool plot_error = false;
};

static double
elapsed_ms(int64_t start_us)
{
    return static_cast<double>(bu_gettime() - start_us) / 1000.0;
}

static double
remaining_deadline_ms(const Run &run)
{
    if (!run.deadline_us)
        return std::numeric_limits<double>::infinity();
    return std::max(0.0,
        static_cast<double>(run.deadline_us - bu_gettime()) / 1000.0);
}

static bool
plot_category_requested(const Options &opts, int category)
{
    switch (category) {
	case ANALYZE_GQA_PLOT_VOLUME:
	    return (opts.measures & VOLUME) != 0;
	case ANALYZE_GQA_PLOT_GAP:
	    return (opts.checks & GAPS) != 0;
	case ANALYZE_GQA_PLOT_OVERLAP:
	    return (opts.checks & OVERLAPS) != 0;
	case ANALYZE_GQA_PLOT_ADJACENT_AIR:
	    return (opts.checks & ADJACENT_AIR) != 0;
	case ANALYZE_GQA_PLOT_EXPOSED_AIR:
	    return (opts.checks & EXPOSED_AIR) != 0;
	default:
	    return false;
    }
}

static bool
plot_category_requested(const Run &run, int category)
{
    return plot_category_requested(run.opts, category);
}

static bool
plot_enabled(const Run &run)
{
    return !run.opts.plot_prefix.empty() || run.report_plot;
}

static void
plot_color(int category, int direction, unsigned char color[3])
{
    static const unsigned char colors[ANALYZE_GQA_PLOT_CATEGORY_COUNT][3] = {
	{128, 192, 255}, {128, 192, 255}, {255, 255, 0},
	{128, 255, 192}, {255, 128, 255}
    };
    const unsigned char *selected = colors[category];
    if (category == ANALYZE_GQA_PLOT_VOLUME && (direction & 1))
	selected = colors[ANALYZE_GQA_PLOT_ADJACENT_AIR];
    VMOVE(color, selected);
}

static analyze_gqa_plot_line
plot_line(const PlotSample &sample, const std::array<double, 3> &start,
    const std::array<double, 3> &end)
{
    analyze_gqa_plot_line line = {};
    line.category = sample.category;
    plot_color(sample.category, sample.direction, line.color);
    VMOVE(line.start, start.data());
    VMOVE(line.end, end.data());
    return line;
}

static void
append_representative_lines(const Run &run, const PlotSample &sample,
    std::vector<analyze_gqa_plot_line> &lines)
{
    std::array<double, 3> center;
    for (int axis = 0; axis < 3; axis++)
	center[axis] = sample.category == ANALYZE_GQA_PLOT_ADJACENT_AIR ?
	    sample.start[axis] :
	    0.5 * (sample.start[axis] + sample.end[axis]);

    double u_width = sample.u_width;
    double v_width = sample.v_width;
    if (!sample.exact_footprint) {
	const double dx = run.grid_max[X] - run.grid_min[X];
	const double dy = run.grid_max[Y] - run.grid_min[Y];
	const double dz = run.grid_max[Z] - run.grid_min[Z];
	const double radius = 0.5 * std::sqrt(dx * dx + dy * dy + dz * dz);
	const double ray_count = static_cast<double>(
	    std::max(static_cast<size_t>(1), run.plotted_ray_extent));
	double proposal_area = M_PI * radius * radius;
	if (run.opts.line_domain == RT_CROFTON_DOMAIN_BOX && !run.targeted_overlap) {
	    vect_t direction;
	    VCROSS(direction, sample.u.data(), sample.v.data());
	    proposal_area = fabs(direction[X]) * dy * dz +
		fabs(direction[Y]) * dx * dz + fabs(direction[Z]) * dx * dy;
	}
	/* A square of area A(d)/N visualizes conditional sampling support;
	 * it is a glyph, not a persistent grid pixel or an error bound. */
	u_width = std::sqrt(proposal_area / ray_count);
	v_width = u_width;
    }
    const double half_u = 0.5 * u_width;
    const double half_v = 0.5 * v_width;
    std::array<std::array<double, 3>, 4> corner;
    for (int axis = 0; axis < 3; axis++) {
	corner[0][axis] = center[axis] - half_u * sample.u[axis] -
	    half_v * sample.v[axis];
	corner[1][axis] = center[axis] + half_u * sample.u[axis] -
	    half_v * sample.v[axis];
	corner[2][axis] = center[axis] + half_u * sample.u[axis] +
	    half_v * sample.v[axis];
	corner[3][axis] = center[axis] - half_u * sample.u[axis] +
	    half_v * sample.v[axis];
    }
    for (size_t i = 0; i < corner.size(); i++)
	lines.push_back(plot_line(sample, corner[i],
	    corner[(i + 1) % corner.size()]));

    if (sample.category == ANALYZE_GQA_PLOT_ADJACENT_AIR) {
	/* A bounded tick makes a zero-separation air transition visible without
	 * suggesting that the whole following air chord is defective. */
	std::array<double, 3> tick_end;
	vect_t direction;
	VSUB2(direction, sample.end.data(), sample.start.data());
	if (MAGNITUDE(direction) < SMALL_FASTF) {
	    VCROSS(direction, sample.u.data(), sample.v.data());
	}
	VUNITIZE(direction);
	const double tick_length = 0.5 * std::min(u_width, v_width);
	for (int axis = 0; axis < 3; axis++)
	    tick_end[axis] = center[axis] + tick_length * direction[axis];
	lines.push_back(plot_line(sample, center, tick_end));
    } else {
	lines.push_back(plot_line(sample, sample.start, sample.end));
    }
}

static uint64_t
plot_priority(const PlotSample &sample)
{
    /* A deterministic min-hash sample gives each occupied cell a mergeable
     * one-element reservoir.  See J. S. Vitter, "Random Sampling with a
     * Reservoir" (1985), https://doi.org/10.1145/3147.3165. */
    const std::array<uint64_t, 4> input = {{
	static_cast<uint64_t>(sample.ray_id),
	static_cast<uint64_t>(sample.category),
	static_cast<uint64_t>(sample.first_bit),
	static_cast<uint64_t>(sample.second_bit)}};
    return bu_data_hash(input.data(), sizeof(input));
}

static PlotKey
plot_key(const Run &run, const PlotSample &sample)
{
    PlotKey key = {sample.category, sample.direction, sample.first_bit,
	sample.second_bit, sample.first_instance, sample.second_instance,
	0, 0, 0};
    const double minimum = static_cast<double>(
	std::numeric_limits<int64_t>::min());
    const double maximum = std::nextafter(static_cast<double>(
	std::numeric_limits<int64_t>::max()), 0.0);
    for (int axis = 0; axis < 3; axis++) {
	const double midpoint =
	    sample.category == ANALYZE_GQA_PLOT_ADJACENT_AIR ?
	    sample.start[axis] :
	    0.5 * (sample.start[axis] + sample.end[axis]);
	const double raw_coordinate = std::floor(
	    (midpoint - run.grid_min[axis]) / run.plot_bin_size);
	const int64_t coordinate = static_cast<int64_t>(std::fmax(minimum,
	    std::fmin(maximum, raw_coordinate)));
	if (axis == X) key.x = coordinate;
	if (axis == Y) key.y = coordinate;
	if (axis == Z) key.z = coordinate;
    }
    return key;
}

static void
consume_representative_samples(Run &run)
{
    for (const PlotSample &sample : run.pending_plot_samples) {
	if (sample.ray_id < SIZE_MAX)
	    run.plotted_ray_extent = std::max(run.plotted_ray_extent,
		sample.ray_id + 1);
	const PlotKey key = plot_key(run, sample);
	const uint64_t priority = plot_priority(sample);
	auto found = run.plot_representatives.find(key);
	const bool diagnostic =
	    sample.category != ANALYZE_GQA_PLOT_VOLUME;
	if (found == run.plot_representatives.end() ||
	    (diagnostic &&
		sample.severity > found->second.sample.severity) ||
	    ((!diagnostic || EQUAL(sample.severity,
		found->second.sample.severity)) &&
		priority < found->second.priority))
	    run.plot_representatives[key] = {sample, priority};
    }
    run.pending_plot_samples.clear();
}

static bool
write_plot_lines(Run &run,
    const std::vector<analyze_gqa_plot_line> &lines)
{
    for (const auto &line : lines) {
	FILE *file = run.plot_files.at(static_cast<size_t>(line.category));
	if (!file) continue;
	pl_color(file, line.color[0], line.color[1], line.color[2]);
	pdv_3line(file, line.start, line.end);
	if (ferror(file)) return false;
    }
    return true;
}

static std::vector<analyze_gqa_plot_line>
representative_plot_lines(const Run &run)
{
    std::vector<analyze_gqa_plot_line> lines;
    lines.reserve(run.plot_representatives.size() *
	REPRESENTATIVE_GLYPH_LINE_COUNT);
    /* Footprint glyphs follow the surfel/point-rendering convention of
     * showing a finite sample support, rather than an infinitely thin ray:
     * Pfister et al. (2000), https://doi.org/10.1145/344779.344936.  The
     * spatial cells are a single-level form of the bounded-detail principle
     * used by QSplat: Rusinkiewicz and Levoy (2000),
     * https://doi.org/10.1145/344779.344940. */
    for (const auto &item : run.plot_representatives)
	append_representative_lines(run, item.second.sample, lines);
    return lines;
}

static void
publish_plot(Run &run, bool force, bool final)
{
    if (!plot_enabled(run)) return;

    if (run.opts.plot_mode == PLOT_ALL) {
	std::vector<analyze_gqa_plot_line> new_lines;
	new_lines.reserve(run.pending_plot_samples.size());
	for (const PlotSample &sample : run.pending_plot_samples)
	    new_lines.push_back(
		plot_line(sample, sample.start, sample.end));
	run.pending_plot_samples.clear();
	if (!run.opts.plot_prefix.empty() &&
	    !write_plot_lines(run, new_lines))
	    run.plot_error = true;
	run.pending_plot_lines.insert(run.pending_plot_lines.end(),
	    new_lines.begin(), new_lines.end());
    } else {
	consume_representative_samples(run);
    }

    const int64_t now_us = bu_gettime();
    const bool due = !run.last_plot_us ||
	static_cast<double>(now_us - run.last_plot_us) / 1000.0 >
	PROGRESS_INTERVAL_MS;
    if (!force && !due) return;
    run.last_plot_us = now_us;

    if (run.opts.plot_mode == PLOT_ALL) {
	if (run.report_plot && !run.pending_plot_lines.empty()) {
	    const analyze_gqa_plot_batch batch = {
		ANALYZE_GQA_PLOT_APPEND, run.pending_plot_lines.data(),
		run.pending_plot_lines.size()};
	    run.report_plot(&batch, run.plot_data);
	}
	run.pending_plot_lines.clear();
    } else {
	const std::vector<analyze_gqa_plot_line> lines =
	    representative_plot_lines(run);
	if (final && !run.opts.plot_prefix.empty() &&
	    !write_plot_lines(run, lines))
	    run.plot_error = true;
	if (run.report_plot) {
	    const analyze_gqa_plot_batch batch = {
		ANALYZE_GQA_PLOT_REPLACE,
		lines.empty() ? NULL : lines.data(), lines.size()};
	    run.report_plot(&batch, run.plot_data);
	}
    }
}

static std::string
temporary_output_path(const std::string &path)
{
    return path + REPORT_TEMP_MARKER + std::to_string(bu_pid()) + "-" +
	std::to_string(bu_gettime());
}

static bool
publish_output(struct bu_vls *out, const std::string &temporary,
    const std::string &path, const char *description)
{
#ifdef HAVE_WINDOWS_H
    /* Windows rename does not replace an existing destination. */
    if (MoveFileExA(temporary.c_str(), path.c_str(),
	MOVEFILE_WRITE_THROUGH | MOVEFILE_REPLACE_EXISTING)) return true;
    const std::string error = "Windows error " + std::to_string(GetLastError());
#else
    if (std::rename(temporary.c_str(), path.c_str()) == 0) return true;
    const std::string error = strerror(errno);
#endif
    bu_vls_printf(out, "Cannot replace %s output %s: %s\n",
	description, path.c_str(), error.c_str());
    bu_file_delete(temporary.c_str());
    return false;
}

static bool
open_plot_files(Run &run)
{
    if (run.opts.plot_prefix.empty()) return true;
    for (int category = 0; category < ANALYZE_GQA_PLOT_CATEGORY_COUNT;
	 category++) {
	if (!plot_category_requested(run, category)) continue;
	const std::string path = plot_file_path(run.opts, category);
	if (bu_file_directory(path.c_str())) {
	    bu_vls_printf(run.result, "Cannot open plot output %s: is a directory\n",
		path.c_str());
	    return false;
	}
	run.plot_temporary_paths[category] = temporary_output_path(path);
	run.plot_files[category] = fopen(
	    run.plot_temporary_paths[category].c_str(), "wb");
	if (!run.plot_files[category]) {
	    bu_vls_printf(run.result, "Cannot open plot output %s: %s\n",
		path.c_str(), strerror(errno));
	    return false;
	}
    }
    return true;
}

static void
close_plot_files(Run &run)
{
    for (FILE *&file : run.plot_files) {
	if (!file) continue;
	if (fclose(file) != 0) run.plot_error = true;
	file = NULL;
    }
}

static bool
finish_plot_files(Run &run, bool publish)
{
    bool valid = true;
    for (int category = 0; category < ANALYZE_GQA_PLOT_CATEGORY_COUNT;
	 category++) {
	const std::string &temporary = run.plot_temporary_paths[category];
	if (temporary.empty()) continue;
	if (publish && valid)
	    valid = publish_output(run.result, temporary,
		plot_file_path(run.opts, category), "plot");
	else
	    bu_file_delete(temporary.c_str());
    }
    return valid;
}

static void
set_plot_basis(PlotSample &sample, const vect_t direction)
{
    vect_t u, v;
    bn_vec_perp(u, direction);
    VUNITIZE(u);
    VCROSS(v, direction, u);
    VUNITIZE(v);
    VMOVE(sample.u.data(), u);
    VMOVE(sample.v.data(), v);
}

static int
plot_direction(const vect_t direction)
{
    int axis = X;
    if (std::fabs(direction[Y]) > std::fabs(direction[axis])) axis = Y;
    if (std::fabs(direction[Z]) > std::fabs(direction[axis])) axis = Z;
    return 3 + 2 * axis + (direction[axis] < 0.0 ? 1 : 0);
}

static int
issue_plot_category(const char *type)
{
    if (!bu_strcmp(type, "overlap")) return ANALYZE_GQA_PLOT_OVERLAP;
    if (!bu_strcmp(type, "adjacent-air"))
	return ANALYZE_GQA_PLOT_ADJACENT_AIR;
    if (!bu_strcmp(type, "exposed-air"))
	return ANALYZE_GQA_PLOT_EXPOSED_AIR;
    return ANALYZE_GQA_PLOT_GAP;
}

static PlotSample
issue_plot_sample(const Issue &issue, int direction)
{
    PlotSample sample;
    sample.category = issue_plot_category(issue.type.c_str());
    sample.direction = direction;
    sample.first_bit = issue.first_bit;
    sample.second_bit = issue.second_bit;
    sample.first_instance = issue.first_instance;
    sample.second_instance = issue.second_instance;
    sample.severity = issue.depth;
    sample.start = issue.start;
    sample.end = issue.plot_end;
    sample.ray_id = issue.ray_id;
    set_plot_basis(sample, issue.ray_direction.data());
    return sample;
}

static PlotSample
grid_issue_plot_sample(const Issue &issue, const vect_t u, const vect_t v,
    double u_width, double v_width, int direction)
{
    PlotSample sample = issue_plot_sample(issue, direction);
    sample.exact_footprint = true;
    sample.u_width = u_width;
    sample.v_width = v_width;
    VMOVE(sample.u.data(), u);
    VMOVE(sample.v.data(), v);
    return sample;
}

static bool
parse_list(const std::string &value, const std::map<std::string, int> &choices,
	   int &flags)
{
    flags = 0;
    size_t start = 0;
    while (start < value.size()) {
	const size_t end = value.find(',', start);
	const std::string item = value.substr(start, end - start);
	auto found = choices.find(item);
	if (found == choices.end()) return false;
	flags |= found->second;
	if (end == std::string::npos) return true;
	start = end + 1;
    }
    return false;
}

static bool
parse_finite_double(const char *value, double &out)
{
    char *end = NULL;
    errno = 0;
    out = std::strtod(value, &end);
    return errno == 0 && end != value && *end == '\0' &&
	std::isfinite(out);
}

static bool
parse_positive_size(const char *value, size_t &out)
{
    char *end = NULL;
    errno = 0;
    unsigned long long parsed = std::strtoull(value, &end, 10);
    if (errno || value[0] == '-' || end == value || *end != '\0' || !parsed ||
	parsed > static_cast<unsigned long long>(SIZE_MAX)) return false;
    out = static_cast<size_t>(parsed);
    return true;
}

static bool
parse_nonnegative_size(const char *value, size_t &out)
{
    char *end = NULL;
    errno = 0;
    unsigned long long parsed = std::strtoull(value, &end, 10);
    if (errno || value[0] == '-' || end == value || *end != '\0' ||
	parsed > static_cast<unsigned long long>(SIZE_MAX)) return false;
    out = static_cast<size_t>(parsed);
    return true;
}

static bool
parse_uint64(const char *value, uint64_t &out)
{
    char *end = NULL;
    errno = 0;
    unsigned long long parsed = std::strtoull(value, &end, 10);
    if (errno || value[0] == '-' || end == value || *end != '\0')
        return false;
    out = static_cast<uint64_t>(parsed);
    return true;
}

static bool
parse_absolute_errors(const std::string &value,
    std::map<std::string, double> &targets)
{
    static const std::set<std::string> names = {
        "volume", "mass", "area", "centroid", "volume-centroid",
	"moments"};
    targets.clear();
    size_t start = 0;
    while (start < value.size()) {
        const size_t end = value.find(',', start);
        const std::string item = value.substr(start, end - start);
        const size_t separator = item.find('=');
        if (separator == std::string::npos || !separator ||
            separator + 1 == item.size())
            return false;
        const std::string name = item.substr(0, separator);
        double tolerance = 0.0;
        if (names.find(name) == names.end() ||
            !parse_finite_double(item.c_str() + separator + 1, tolerance) ||
            tolerance <= 0.0 || targets.find(name) != targets.end())
            return false;
        targets[name] = tolerance;
        if (end == std::string::npos) return true;
        start = end + 1;
    }
    return false;
}

static bool
absolute_path(const char *path)
{
    if (path[0] == '/' || path[0] == BU_DIR_SEPARATOR) return true;
    return std::isalpha(static_cast<unsigned char>(path[0])) && path[1] == ':' &&
	(path[2] == '/' || path[2] == BU_DIR_SEPARATOR);
}

static bool
normalized_path(const char *path, std::string &normalized)
{
    /* Resolve the existing parent even when an output has not been created
     * yet.  A whole-path realpath falls back to the original spelling for
     * new files, hiding aliases through symlinked directories. */
    std::string prefix(path);
    std::string suffix;
    while (!bu_file_exists(prefix.c_str(), NULL)) {
	char *parent = bu_path_dirname(prefix.c_str());
	const std::string parent_path(parent);
	bu_free(parent, "parent path");
	if (parent_path == prefix) return false;
	std::vector<char> basename(prefix.size() + 2);
	bu_path_basename(prefix.c_str(), basename.data());
	suffix = std::string(basename.data()) +
	    (suffix.empty() ? "" : std::string(1, BU_DIR_SEPARATOR) + suffix);
	prefix = parent_path;
    }
    char resolved[MAXPATHLEN] = {0};
    bu_file_realpath(prefix.c_str(), resolved);
    std::string full_path(resolved);
    if (!absolute_path(resolved)) {
	char cwd[MAXPATHLEN] = {0};
	if (!bu_getcwd(cwd, sizeof(cwd))) return false;
	full_path.assign(cwd).append(1, BU_DIR_SEPARATOR).append(resolved);
    }
    if (!suffix.empty()) full_path.append(1, BU_DIR_SEPARATOR).append(suffix);
    const char *normalized_result = bu_path_normalize(full_path.c_str());
    if (!normalized_result) return false;
    normalized.assign(normalized_result);
    return true;
}

static bool
paths_conflict(const std::string &first, const char *second)
{
    if (first.empty() || !second || !second[0]) return false;
    if (first == second || bu_file_same(first.c_str(), second)) return true;
    /* bu_file_same cannot compare two output paths before either exists. */
    std::string normalized_first;
    std::string normalized_second;
    return normalized_path(first.c_str(), normalized_first) &&
	normalized_path(second, normalized_second) &&
	normalized_first == normalized_second;
}

enum AnalysisOption {
    ANALYSIS_MEASURE,
    ANALYSIS_CHECK,
    ANALYSIS_SAMPLER,
    ANALYSIS_SEQUENCE,
    ANALYSIS_LINE_DOMAIN,
    ANALYSIS_RAYS,
    ANALYSIS_SPACING,
    ANALYSIS_STABILITY,
    ANALYSIS_TIME,
    ANALYSIS_AIR,
    ANALYSIS_REFINE,
    ANALYSIS_SEED,
    ANALYSIS_AZIMUTH,
    ANALYSIS_ELEVATION,
    ANALYSIS_RELATIVE_ERROR,
    ANALYSIS_ABSOLUTE_ERROR,
    ANALYSIS_ACCURACY_SCOPE,
    ANALYSIS_TOLERANCE,
    ANALYSIS_JSON,
    ANALYSIS_INVALID_RAYS,
    ANALYSIS_DENSITY,
    ANALYSIS_PLOT_PREFIX,
    ANALYSIS_PLOT_MODE,
    ANALYSIS_PLOT_RESOLUTION,
    ANALYSIS_OPTION_COUNT
};

struct AnalysisOptionState {
    Options *opts = NULL;
    bool measure_set = false;
    bool check_set = false;
    bool sequence_set = false;
    bool line_domain_set = false;
    bool rays_set = false;
    bool spacing_set = false;
    bool stability_set = false;
    bool time_set = false;
    bool refine_set = false;
    bool accuracy_scope_set = false;
    bool plot_mode_set = false;
    bool plot_resolution_set = false;
    int uncertainty = 0;
    int plot_view = 0;
};

struct AnalysisOptionTarget {
    AnalysisOptionState *state = NULL;
    AnalysisOption option = ANALYSIS_OPTION_COUNT;
    const char *name = NULL;
};

struct AnalysisOptionDefinition {
    AnalysisOption option;
    const char *name;
    const char *argument;
    const char *help;
};

static int
parse_analysis_option(struct bu_vls *msg, size_t argc, const char **argv,
    void *set_var)
{
    static const std::map<std::string, int> measures = {
	{"volume", VOLUME}, {"mass", MASS}, {"area", AREA},
	{"centroid", CENTROID}, {"volume-centroid", VOLUME_CENTROID},
	{"moments", MOMENTS}, {"bounds", BOUNDS}};
    static const std::map<std::string, int> checks = {
	{"overlaps", OVERLAPS}, {"gaps", GAPS},
	{"adjacent-air", ADJACENT_AIR}, {"exposed-air", EXPOSED_AIR}};
    AnalysisOptionTarget *target = static_cast<AnalysisOptionTarget *>(set_var);
    if (!target || !target->state || !target->state->opts) {
	if (msg) bu_vls_printf(msg, "Internal GQA option parser error.\n");
	return -1;
    }
    BU_OPT_CHECK_ARGV0(msg, argc, argv, target->name);

    AnalysisOptionState &state = *target->state;
    Options &opts = *state.opts;
    const char *value = argv[0];
    bool valid = true;
    switch (target->option) {
	case ANALYSIS_MEASURE:
	    state.measure_set = true;
	    valid = parse_list(value, measures, opts.measures);
	    break;
	case ANALYSIS_CHECK:
	    state.check_set = true;
	    valid = parse_list(value, checks, opts.checks);
	    break;
	case ANALYSIS_SAMPLER:
	    valid = !bu_strcmp(value, "grid") ||
		!bu_strcmp(value, "grid-rotated") ||
		!bu_strcmp(value, "crofton");
	    opts.sampler = !bu_strcmp(value, "crofton") ? CROFTON :
		(!bu_strcmp(value, "grid-rotated") ? GRID_ROTATED : GRID_AXIS);
	    break;
	case ANALYSIS_SEQUENCE:
	    state.sequence_set = true;
	    if (!bu_strcmp(value, "random"))
		opts.sequence = RT_CROFTON_SEQUENCE_RANDOM;
	    else if (!bu_strcmp(value, "qmc"))
		opts.sequence = RT_CROFTON_SEQUENCE_QMC;
	    else
		valid = false;
	    break;
	case ANALYSIS_RAYS:
	    state.rays_set = true;
	    opts.rays_set = true;
	    valid = parse_positive_size(value, opts.rays);
	    break;
	case ANALYSIS_LINE_DOMAIN:
	    state.line_domain_set = true;
	    valid = !bu_strcmp(value, "sphere") || !bu_strcmp(value, "box");
	    opts.line_domain = !bu_strcmp(value, "box") ?
		RT_CROFTON_DOMAIN_BOX : RT_CROFTON_DOMAIN_SPHERE;
	    break;
	case ANALYSIS_SPACING:
	    state.spacing_set = true;
	    opts.spacing_set = true;
	    valid = parse_finite_double(value, opts.spacing) && opts.spacing > 0.0;
	    break;
	case ANALYSIS_STABILITY:
	    state.stability_set = true;
	    opts.stability_set = true;
	    valid = parse_finite_double(value, opts.stability) && opts.stability > 0.0;
	    break;
	case ANALYSIS_TIME:
	    state.time_set = true;
	    opts.time_set = true;
	    valid = parse_finite_double(value, opts.time_ms) && opts.time_ms > 0.0;
	    break;
	case ANALYSIS_AIR:
	    valid = !bu_strcmp(value, "include") || !bu_strcmp(value, "exclude");
	    opts.include_air = !bu_strcmp(value, "include");
	    break;
	case ANALYSIS_REFINE:
	    state.refine_set = true;
	    opts.refine_set = true;
	    valid = parse_nonnegative_size(value, opts.refine_levels) &&
		opts.refine_levels <= MAX_GRID_REFINEMENT_LEVELS;
	    break;
	case ANALYSIS_SEED:
	    opts.seed_set = true;
	    valid = parse_uint64(value, opts.seed);
	    break;
	case ANALYSIS_AZIMUTH:
	    opts.azimuth_set = true;
	    valid = parse_finite_double(value, opts.azimuth_degrees);
	    break;
	case ANALYSIS_ELEVATION:
	    opts.elevation_set = true;
	    valid = parse_finite_double(value, opts.elevation_degrees) &&
		opts.elevation_degrees >= -90.0 &&
		opts.elevation_degrees <= 90.0;
	    break;
	case ANALYSIS_RELATIVE_ERROR:
	    valid = parse_finite_double(value, opts.relative_error) &&
		opts.relative_error > 0.0;
	    opts.uncertainty = valid;
	    break;
	case ANALYSIS_ABSOLUTE_ERROR:
	    valid = parse_absolute_errors(value, opts.absolute_error);
	    opts.uncertainty = valid;
	    break;
	case ANALYSIS_ACCURACY_SCOPE:
	    state.accuracy_scope_set = true;
	    valid = !bu_strcmp(value, "model") || !bu_strcmp(value, "all");
	    opts.accuracy_scope_all = !bu_strcmp(value, "all");
	    break;
	case ANALYSIS_TOLERANCE:
	    valid = parse_finite_double(value, opts.tolerance) &&
		opts.tolerance >= 0.0;
	    break;
	case ANALYSIS_JSON:
	    opts.json_path = value;
	    valid = value[0] != '\0';
	    break;
	case ANALYSIS_INVALID_RAYS:
	    opts.invalid_path = value;
	    valid = value[0] != '\0';
	    break;
	case ANALYSIS_DENSITY:
	    opts.density_path = value;
	    valid = value[0] != '\0';
	    break;
	case ANALYSIS_PLOT_PREFIX:
	    opts.plot_prefix = value;
	    valid = value[0] != '\0';
	    break;
	case ANALYSIS_PLOT_MODE:
	    state.plot_mode_set = true;
	    valid = !bu_strcmp(value, "all") ||
		!bu_strcmp(value, "representative");
	    opts.plot_mode = !bu_strcmp(value, "all") ?
		PLOT_ALL : PLOT_REPRESENTATIVE;
	    break;
	case ANALYSIS_PLOT_RESOLUTION:
	    state.plot_resolution_set = true;
	    valid = parse_finite_double(value, opts.plot_resolution) &&
		opts.plot_resolution > 0.0;
	    break;
	case ANALYSIS_OPTION_COUNT:
	    valid = false;
	    break;
    }
    if (!valid) {
	if (msg)
	    bu_vls_printf(msg, "Invalid value for --%s: %s\n",
		target->name, value);
	return -1;
    }
    return 1;
}

static void
set_analysis_option(struct bu_opt_desc &descriptor,
    AnalysisOptionTarget &target, AnalysisOptionState &state,
    AnalysisOption option, const char *name, const char *argument,
    const char *help)
{
    target.state = &state;
    target.option = option;
    target.name = name;
    BU_OPT(descriptor, "", name, argument, &parse_analysis_option, &target,
	help);
}

static int
parse_analysis_arguments(struct bu_vls *msg, std::vector<const char *> &args,
    AnalysisOptionState &state)
{
    static const AnalysisOptionDefinition definitions[ANALYSIS_OPTION_COUNT] = {
	{ANALYSIS_MEASURE, "measure", "list", "Select reported measures"},
	{ANALYSIS_CHECK, "check", "list", "Select geometry checks"},
	{ANALYSIS_SAMPLER, "sampler", "grid|grid-rotated|crofton", "Select sampler"},
	{ANALYSIS_SEQUENCE, "sequence", "random|qmc", "Select ray sequence"},
	{ANALYSIS_LINE_DOMAIN, "line-domain", "box|sphere", "Select Crofton line proposal"},
	{ANALYSIS_RAYS, "rays", "count", "Set Crofton ray count"},
	{ANALYSIS_SPACING, "spacing", "mm", "Set grid spacing"},
	{ANALYSIS_STABILITY, "stability", "mm", "Set stability tolerance"},
	{ANALYSIS_TIME, "time", "ms", "Set time limit"},
	{ANALYSIS_AIR, "air", "include|exclude", "Control air regions"},
	{ANALYSIS_REFINE, "refine", "levels", "Set grid refinement levels"},
	{ANALYSIS_SEED, "seed", "value", "Set randomization seed"},
	{ANALYSIS_AZIMUTH, "azimuth", "degrees", "Set rotated-grid azimuth"},
	{ANALYSIS_ELEVATION, "elevation", "degrees", "Set rotated-grid elevation"},
	{ANALYSIS_RELATIVE_ERROR, "relative-error", "fraction",
	    "Set relative accuracy target"},
	{ANALYSIS_ABSOLUTE_ERROR, "absolute-error", "targets",
	    "Set absolute accuracy targets"},
	{ANALYSIS_ACCURACY_SCOPE, "accuracy-scope", "model|all",
	    "Set accuracy target scope"},
	{ANALYSIS_TOLERANCE, "tolerance", "mm", "Set issue tolerance"},
	{ANALYSIS_JSON, "json", "file", "Write JSON report"},
	{ANALYSIS_INVALID_RAYS, "invalid-rays", "file", "Write invalid rays"},
	{ANALYSIS_DENSITY, "density", "file", "Read density table"},
	{ANALYSIS_PLOT_PREFIX, "plot-prefix", "prefix", "Write Plot3 files"},
	{ANALYSIS_PLOT_MODE, "plot-mode", "all|representative",
	    "Select plot detail"},
	{ANALYSIS_PLOT_RESOLUTION, "plot-resolution", "mm",
	    "Set representative plot cell size"}
    };
    struct bu_opt_desc descriptors[ANALYSIS_OPTION_COUNT + 3];
    AnalysisOptionTarget targets[ANALYSIS_OPTION_COUNT];

    for (size_t i = 0; i < ANALYSIS_OPTION_COUNT; i++) {
	const AnalysisOptionDefinition &definition = definitions[i];
	set_analysis_option(descriptors[i], targets[i], state, definition.option,
	    definition.name, definition.argument, definition.help);
    }
    BU_OPT(descriptors[ANALYSIS_OPTION_COUNT], "", "uncertainty", "", NULL,
	&state.uncertainty, "Report uncertainty");
    BU_OPT(descriptors[ANALYSIS_OPTION_COUNT + 1], "", "plot-view", "", NULL,
	&state.plot_view, "Update the active view while sampling");
    BU_OPT_NULL(descriptors[ANALYSIS_OPTION_COUNT + 2]);

    const char *empty = NULL;
    return bu_opt_parse(msg, args.size(), args.empty() ? &empty : args.data(),
	descriptors);
}

static bool
is_unknown_analysis_option(const char *argument)
{
    return argument && std::strlen(argument) > 2 && argument[0] == '-' &&
	argument[1] == '-';
}

static int
analysis_positionals(int argc, const char *argv[], std::vector<const char *> &args)
{
    if (!argv || argc < 2 || !argv[1] || bu_strcmp(argv[1], "--analyze"))
	return -1;
    for (int i = 2; i < argc; i++) {
	if (!argv[i]) return -1;
	args.push_back(argv[i]);
    }
    Options opts;
    AnalysisOptionState state;
    state.opts = &opts;
    const int positional = parse_analysis_arguments(NULL, args, state);
    for (int i = 0; i < positional; i++)
	if (is_unknown_analysis_option(args[i])) return -1;
    return positional;
}

static bool
parse_options(struct db_i *dbip, struct bu_vls *result, int argc,
    const char *argv[], Options &opts)
{
    if (!argv || argc < 2) return false;
    std::vector<const char *> args;
    for (int i = 2; i < argc; i++) {
	if (!argv[i]) return false;
	args.push_back(argv[i]);
    }
    AnalysisOptionState state;
    state.opts = &opts;
    const int positional = parse_analysis_arguments(result, args, state);
    if (positional < 0) return false;
    opts.uncertainty = opts.uncertainty || state.uncertainty;
    opts.plot_view = state.plot_view;
    for (int i = 0; i < positional; i++) {
	if (is_unknown_analysis_option(args[i])) {
	    bu_vls_printf(result, "Invalid analysis option: %s\n", args[i]);
	    return false;
	}
	opts.objects.push_back(args[i]);
    }
    if (!state.measure_set && !state.check_set) opts.measures = VOLUME | AREA;
    bool absolute_targets_valid = true;
    for (const auto &target : opts.absolute_error) {
        const int required_measure =
            target.first == "volume" ? VOLUME :
            target.first == "mass" ? MASS :
            target.first == "area" ? AREA :
            target.first == "centroid" ? CENTROID :
            target.first == "volume-centroid" ? VOLUME_CENTROID : MOMENTS;
        if (!(opts.measures & required_measure)) {
            absolute_targets_valid = false;
            break;
        }
    }
    const bool crofton = opts.sampler == CROFTON;
    const bool rotated = opts.sampler == GRID_ROTATED;
    if (opts.objects.empty() ||
	(!crofton && (state.sequence_set || state.line_domain_set || state.rays_set || opts.seed_set)) ||
	(crofton && state.spacing_set) ||
	(crofton && state.refine_set) ||
	(!rotated && (opts.azimuth_set || opts.elevation_set)) ||
	(opts.uncertainty && opts.time_ms > 0.0 &&
	    opts.relative_error <= 0.0 && opts.absolute_error.empty()) ||
	(opts.uncertainty && (!crofton || opts.checks ||
	    opts.stability > 0.0 || opts.measures == 0 ||
	    !(opts.measures & (VOLUME | MASS | AREA | CENTROID | MOMENTS |
		VOLUME_CENTROID)) ||
	    opts.rays < 2 * UNCERTAINTY_REPLICATES ||
	    !opts.invalid_path.empty())) ||
        !absolute_targets_valid ||
	(state.accuracy_scope_set && !opts.uncertainty) ||
	((state.plot_mode_set || state.plot_resolution_set) &&
	    opts.plot_prefix.empty() && !opts.plot_view) ||
	(state.plot_resolution_set && opts.plot_mode == PLOT_ALL) ||
	((opts.measures & (CENTROID | MOMENTS)) && !(opts.measures & MASS))) {
	bu_vls_printf(result,
	    "Usage: gqa --analyze [--measure volume,mass,area,centroid,volume-centroid,moments,bounds] "
	    "[--check overlaps,gaps,adjacent-air,exposed-air] "
	    "[--sampler grid|grid-rotated|crofton] [--sequence random|qmc] "
	    "[--line-domain box|sphere] "
	    "[--spacing mm|--rays count] [--stability mm] [--time ms] "
	    "[--refine levels] [--azimuth degrees] [--elevation degrees] "
	    "[--air include|exclude] [--seed value] "
	    "[--uncertainty] [--relative-error fraction] "
	    "[--absolute-error measure=value[,measure=value...]] "
	    "[--accuracy-scope model|all] [--tolerance mm] [--density file] "
	    "[--json file] [--invalid-rays file] [--plot-prefix prefix] "
	    "[--plot-view] [--plot-mode all|representative] "
	    "[--plot-resolution mm] object [objects...]\n");
	return false;
    }
    if (!opts.plot_prefix.empty()) {
	for (int category = 0; category < ANALYZE_GQA_PLOT_CATEGORY_COUNT;
	     category++) {
	    if (!plot_category_requested(opts, category)) continue;
	    const std::string path = plot_file_path(opts, category);
	    for (int previous = 0; previous < category; previous++) {
		if (plot_category_requested(opts, previous) &&
		    paths_conflict(path, plot_file_path(opts, previous).c_str())) {
		    bu_vls_printf(result, "Analysis plot files must be distinct from each other.\n");
		    return false;
		}
	    }
	    if (paths_conflict(path, dbip->dbi_filename) ||
		paths_conflict(path, opts.density_path.c_str()) ||
		paths_conflict(path, opts.json_path.c_str()) ||
		paths_conflict(path, opts.invalid_path.c_str())) {
		bu_vls_printf(result,
		    "Analysis plot files must be distinct from inputs and other outputs.\n");
		return false;
	    }
	}
    }
    if ((!opts.plot_prefix.empty() || opts.plot_view) &&
	!(opts.measures & VOLUME) && !opts.checks) {
	bu_vls_printf(result,
	    "Plot output requires the volume measure or a geometry check.\n");
	return false;
    }
    if (paths_conflict(opts.json_path, dbip->dbi_filename) ||
        paths_conflict(opts.invalid_path, dbip->dbi_filename) ||
        paths_conflict(opts.json_path, opts.density_path.c_str()) ||
        paths_conflict(opts.invalid_path, opts.density_path.c_str()) ||
        paths_conflict(opts.json_path, opts.invalid_path.c_str())) {
	bu_vls_printf(result,
	    "Analysis output files must be distinct from inputs and each other.\n");
	return false;
    }
    if (crofton && opts.sequence == RT_CROFTON_SEQUENCE_QMC &&
	!rt_crofton_qmc_available()) {
	bu_vls_printf(result, "QMC is unavailable in this build.\n");
	return false;
    }
    return true;
}

static void add_metric(Metric &to, const Metric &from);

static bool
measurement_stability(double &change, const Metric &current,
    const Metric &previous, int measures)
{
    change = 0.0;
    if (measures & MASS) {
	const double current_radius = current.mass > 0.0 ?
	    std::cbrt(3.0 * current.mass /
		(4.0 * M_PI * MASS_RADIUS_REFERENCE_DENSITY_G_MM3)) : 0.0;
	const double previous_radius = previous.mass > 0.0 ?
	    std::cbrt(3.0 * previous.mass /
		(4.0 * M_PI * MASS_RADIUS_REFERENCE_DENSITY_G_MM3)) : 0.0;
	change = std::fabs(current_radius - previous_radius);
    }
    if (measures & VOLUME_CENTROID) {
	if (current.volume <= 0.0 || previous.volume <= 0.0) return false;
	double difference_squared = 0.0;
	for (size_t axis = 0; axis < current.volume_center.size(); axis++) {
	    const double delta =
		(current.volume_origin[axis] + current.volume_center[axis]) -
		(previous.volume_origin[axis] + previous.volume_center[axis]);
	    difference_squared += delta * delta;
	}
	change = std::max(change, std::sqrt(difference_squared));
    }
    if (!(measures & (CENTROID | MOMENTS))) return true;
    if (current.mass <= 0.0 || previous.mass <= 0.0) return false;

    double centroid_change_squared = 0.0;
    for (size_t axis = 0; axis < current.center.size(); axis++) {
	const double delta = (current.origin[axis] + current.center[axis]) -
	    (previous.origin[axis] + previous.center[axis]);
	centroid_change_squared += delta * delta;
    }
    if (measures & CENTROID)
	change = std::max(change, std::sqrt(centroid_change_squared));

    if (measures & MOMENTS) {
	double difference_squared = 0.0;
	for (size_t component = 0; component < current.inertia.size(); component++) {
	    const double delta = current.inertia[component] / current.mass -
		previous.inertia[component] / previous.mass;
	    difference_squared += (component < 3 ? 1.0 : 2.0) * delta * delta;
	}
	const double current_rg = std::sqrt(std::max(0.0,
	    (current.inertia[0] + current.inertia[1] + current.inertia[2]) /
	    (2.0 * current.mass)));
	const double previous_rg = std::sqrt(std::max(0.0,
	    (previous.inertia[0] + previous.inertia[1] + previous.inertia[2]) /
	    (2.0 * previous.mass)));
	const double scale = std::max(current_rg, previous_rg);
	if (scale <= SMALL_FASTF) return false;
	change = std::max(change,
	    std::sqrt(difference_squared) / (2.0 * scale));
    }
    return std::isfinite(change);
}
static void reset_measurements(Run &run);

static std::string
issue_key(const Issue &issue)
{
    return issue.type + "\n" + issue.first + "\n" +
	std::to_string(issue.first_bit) + "\n" + issue.second + "\n" +
	std::to_string(issue.second_bit);
}

static Issue
make_issue(const char *type, const struct region *first,
    const struct region *second, double depth, const point_t start,
    const point_t end, const struct xray *ray, size_t ray_id,
    const fastf_t *plot_end = NULL)
{
    Issue issue;
    issue.type = type;
    issue.first = first ? first->reg_name : "";
    issue.second = second ? second->reg_name : "";
    issue.first_instance = first ? first->reg_instnum : -1;
    issue.second_instance = second ? second->reg_instnum : -1;
    issue.first_bit = first ? first->reg_bit : -1;
    issue.second_bit = second ? second->reg_bit : -1;
    if (issue.type == "overlap" &&
	std::make_pair(issue.second, issue.second_bit) <
	std::make_pair(issue.first, issue.first_bit)) {
	std::swap(issue.first, issue.second);
	std::swap(issue.first_instance, issue.second_instance);
	std::swap(issue.first_bit, issue.second_bit);
    }
    issue.depth = depth;
    issue.start = {{start[X], start[Y], start[Z]}};
    issue.end = {{end[X], end[Y], end[Z]}};
    issue.plot_end = plot_end ?
	std::array<double, 3>{{plot_end[X], plot_end[Y], plot_end[Z]}} :
	issue.end;
    issue.ray_origin = {{ray->r_pt[X], ray->r_pt[Y], ray->r_pt[Z]}};
    issue.ray_direction = {{ray->r_dir[X], ray->r_dir[Y], ray->r_dir[Z]}};
    issue.ray_id = ray_id;
    return issue;
}

static void
store_issue(std::vector<Issue> &issues,
    std::map<std::string, std::pair<size_t, size_t>> &groups,
    bool keep_all, const Issue &issue)
{
    auto &group = groups[issue_key(issue)];
    if (!keep_all) {
	if (group.first == 0) {
	    group.second = issues.size();
	    issues.push_back(issue);
	} else if (issue.depth > issues[group.second].depth) {
	    issues[group.second] = issue;
	}
    } else {
	if (group.first == 0 || issue.depth > issues[group.second].depth)
	    group.second = issues.size();
	issues.push_back(issue);
    }
    group.first++;
}

static void
record_issue(Run *run, const char *type, const struct region *first,
		     const struct region *second,
		     double depth, const point_t start, const point_t end,
             const struct xray *ray, size_t ray_id,
		     const fastf_t *plot_end = NULL)
{
    const Issue issue = make_issue(type, first, second, depth, start, end,
	ray, ray_id, plot_end);
    store_issue(run->issues, run->groups, !run->opts.json_path.empty(), issue);
    const int category = issue_plot_category(type);
    if (plot_enabled(*run) && plot_category_requested(*run, category)) {
	run->pending_plot_samples.push_back(issue_plot_sample(issue,
	    plot_direction(ray->r_dir)));
    }
}

static bool
load_density_table(Run &run, const struct analyze_gqa_context *context)
{
    if (run.densities) return true;
    char *source = NULL;
    struct analyze_densities *densities = NULL;
    if (!context->load_densities ||
	context->load_densities(&densities, &source,
	    run.opts.density_path.empty() ? NULL :
	    run.opts.density_path.c_str(), context->density_data) != ANALYZE_OK ||
	!densities) {
	bu_vls_printf(run.result, "Mass requires a readable density table.\n");
	if (source) bu_free(source, "density source");
	return false;
    }
    run.densities = densities;
    bool conflict = source && (paths_conflict(run.opts.json_path, source) ||
	paths_conflict(run.opts.invalid_path, source));
    if (source && !run.opts.plot_prefix.empty()) {
	for (int category = 0; category < ANALYZE_GQA_PLOT_CATEGORY_COUNT; category++) {
	    if (plot_category_requested(run.opts, category))
		conflict = conflict || paths_conflict(plot_file_path(run.opts, category), source);
	}
    }
    if (source) bu_free(source, "density source");
    if (conflict)
	bu_vls_printf(run.result, "Analysis output cannot replace the density source.\n");
    return !conflict;
}

static bool
physical_density(Run &run, const char *value, const char *name,
    double &density)
{
    if (!parse_finite_double(value, density) || density < 0.0) {
	bu_vls_printf(run.result, "Invalid physical density %s on material %s.\n",
	    value, name);
	return false;
    }
    density /= CUBIC_MM_PER_CUBIC_CM;
    return true;
}

static bool
numeric_material_densities(Run &run, const std::set<long> &selected_ids,
    std::map<long, double> &densities)
{
    if (selected_ids.empty()) return true;
    struct directory *dp;
    FOR_ALL_DIRECTORY_START(dp, run.dbip) {
	if (dp->d_major_type != DB5_MAJORTYPE_BRLCAD ||
	    dp->d_minor_type != DB5_MINORTYPE_BRLCAD_MATERIAL)
	    continue;
	struct rt_db_internal material;
	RT_DB_INTERNAL_INIT(&material);
	if (rt_db_get_internal(&material, dp, run.dbip, NULL) < 0) {
	    bu_vls_printf(run.result, "Cannot read material %s.\n", dp->d_namep);
	    return false;
	}
	const auto *properties = static_cast<const struct rt_material_internal *>(
	    material.idb_ptr);
	const char *id_value = bu_avs_get(&properties->physicalProperties, "id");
	const char *density_value = bu_avs_get(&properties->physicalProperties, "density");
	char *end = NULL;
	errno = 0;
	const long id = id_value ? std::strtol(id_value, &end, 10) : -1;
	const bool selected = id_value && !errno && end != id_value &&
	    *end == '\0' && id >= 0 && selected_ids.count(id);
	bool valid = true;
	if (selected && density_value) {
	    double density;
	    valid = physical_density(run, density_value, dp->d_namep, density);
	    if (valid) {
		auto previous = densities.find(id);
		if (previous != densities.end() && !EQUAL(previous->second, density)) {
		    bu_vls_printf(run.result,
			"Conflicting material densities for GIFT material code %ld.\n", id);
		    valid = false;
		} else {
		    densities[id] = density;
		}
	    }
	}
	rt_db_free_internal(&material);
	if (!valid) return false;
    } FOR_ALL_DIRECTORY_END;
    return true;
}

static bool
material_reference(Run &run, const struct region *region, std::string &reference)
{
    const char *leaf = strrchr(region->reg_name, '/');
    leaf = leaf ? leaf + 1 : region->reg_name;
    struct directory *dp = db_lookup(run.dbip, leaf, LOOKUP_QUIET);
    struct bu_attribute_value_set attributes = BU_AVS_INIT_ZERO;
    if (!dp || db5_get_attributes(run.dbip, &attributes, dp) != 0) {
	bu_avs_free(&attributes);
	bu_vls_printf(run.result, "Cannot read material attributes for %s.\n",
	    region->reg_name);
	return false;
    }
    const char *attribute = bu_avs_get(&attributes, "material_name");
    reference = attribute ? attribute : "";
    bu_avs_free(&attributes);
    if (reference == "(null)" || reference == "del") reference.clear();
    return true;
}

static bool
region_density(Run &run, const struct analyze_gqa_context *context,
    const std::map<long, double> &material_densities,
    const struct region *region, const std::string &reference, double &density)
{
    long id = region->reg_gmater;
    if (reference.empty()) {
	auto material = material_densities.find(id);
	if (material != material_densities.end()) {
	    density = material->second;
	    return true;
	}
	if (!load_density_table(run, context)) return false;
	density = analyze_densities_density(run.densities, id);
	if (std::isfinite(density) && density >= 0.0) return true;
	bu_vls_printf(run.result,
	    "Error: Density %ld on region %s is not defined in the density table.\n",
	    id, region->reg_name);
	return false;
    }

    struct directory *dp = db_lookup(run.dbip, reference.c_str(), LOOKUP_QUIET);
    struct rt_db_internal material;
    RT_DB_INTERNAL_INIT(&material);
    if (!dp || rt_db_get_internal(&material, dp, run.dbip, NULL) < 0) {
	bu_vls_printf(run.result, "Cannot read material %s for region %s.\n",
	    reference.c_str(), region->reg_name);
	return false;
    }
    if (material.idb_minor_type != DB5_MINORTYPE_BRLCAD_MATERIAL) {
	rt_db_free_internal(&material);
	bu_vls_printf(run.result, "%s referenced by region %s is not a material.\n",
	    reference.c_str(), region->reg_name);
	return false;
    }
    const auto *properties = static_cast<const struct rt_material_internal *>(
	material.idb_ptr);
    const char *value = bu_avs_get(&properties->physicalProperties, "density");
    if (value) {
	const bool valid = physical_density(run, value, reference.c_str(), density);
	rt_db_free_internal(&material);
	return valid;
    }
    const std::string name = bu_vls_cstr(&properties->name);
    rt_db_free_internal(&material);

    /* As in legacy GQA, the material object's name selects the density
     * entry, taking precedence over the region's numeric GIFT code. */
    if (!load_density_table(run, context)) return false;
    if (analyze_densities_id(&id, 1, run.densities, name.c_str()) != 1) {
	bu_vls_printf(run.result,
	    "Material %s on region %s must identify exactly one density-table entry.\n",
	    name.c_str(), region->reg_name);
	return false;
    }
    density = analyze_densities_density(run.densities, id);
    if (!std::isfinite(density) || density < 0.0) {
	bu_vls_printf(run.result, "Invalid density on material %s for region %s.\n",
	    name.c_str(), region->reg_name);
	return false;
    }
    return true;
}

static bool
prepare_materials(Run &run, const struct analyze_gqa_context *context)
{
    if (!(run.opts.measures & MASS)) return true;
    if (!run.opts.density_path.empty() && !load_density_table(run, context))
	return false;
    std::map<const struct region *, std::string> references;
    std::set<long> numeric_ids;
    struct region *region;
    for (BU_LIST_FOR(region, region, &run.rtip->HeadRegion)) {
	if (!run.opts.include_air && region->reg_aircode) continue;
	std::string reference;
	if (!material_reference(run, region, reference)) return false;
	if (reference.empty()) numeric_ids.insert(region->reg_gmater);
	references.emplace(region, reference);
    }
    std::map<long, double> material_densities;
    if (!numeric_material_densities(run, numeric_ids, material_densities))
	return false;
    for (const auto &entry : references) {
	const struct region *contributor = entry.first;
	double density;
	if (!region_density(run, context, material_densities, contributor,
	    entry.second, density))
	    return false;
	if (contributor->reg_los < 1) {
	    bu_vls_printf(run.result, "Invalid LOS %d on region %s.\n",
		contributor->reg_los, contributor->reg_name);
	    return false;
	}
	run.region_densities.emplace(contributor, density * contributor->reg_los * 0.01);
    }
    return true;
}

static double
density_for(Run *run, std::set<std::string> &bad_materials,
    const struct region *region)
{
    if (!(run->opts.measures & MASS)) return 0.0;
    const auto density = run->region_densities.find(region);
    if (density == run->region_densities.end()) {
	bad_materials.insert(region->reg_name);
	return 0.0;
    }
    return density->second;
}

static double
density_for(Run *run, const struct region *region)
{
    return density_for(run, run->bad_materials, region);
}

static void
accumulate_segment(Metric &metric, double volume, double mass,
		   const point_t in_point, const point_t out_point,
		   const double transverse_covariance[6])
{
    Metric segment;
    segment.volume = volume;
    segment.mass = mass;
    segment.hits = 1;
    double delta[3];
    for (int axis = 0; axis < 3; axis++) {
	delta[axis] = out_point[axis] - in_point[axis];
	segment.volume_origin[axis] = in_point[axis];
	segment.volume_center[axis] = delta[axis] * 0.5;
	segment.origin[axis] = in_point[axis];
	segment.center[axis] = delta[axis] * 0.5;
    }
    /* Integrate the chord about its own midpoint.  Grid rays also represent
     * clipped transverse cells; Crofton rays have no transverse extent. */
    const double x2 = delta[X]*delta[X]/12.0 + transverse_covariance[0];
    const double y2 = delta[Y]*delta[Y]/12.0 + transverse_covariance[1];
    const double z2 = delta[Z]*delta[Z]/12.0 + transverse_covariance[2];
    segment.inertia[0] = mass * (y2 + z2);
    segment.inertia[1] = mass * (x2 + z2);
    segment.inertia[2] = mass * (x2 + y2);
    segment.inertia[3] = -mass * (delta[X]*delta[Y]/12.0 + transverse_covariance[3]);
    segment.inertia[4] = -mass * (delta[X]*delta[Z]/12.0 + transverse_covariance[4]);
    segment.inertia[5] = -mass * (delta[Y]*delta[Z]/12.0 + transverse_covariance[5]);
    add_metric(metric, segment);
}

struct GridView {
    point_t center = VINIT_ZERO;
    vect_t direction = VINIT_ZERO;
    vect_t u = VINIT_ZERO;
    vect_t v = VINIT_ZERO;
    double direction_min = 0.0;
    double u_min = 0.0;
    double u_max = 0.0;
    double v_min = 0.0;
    double v_max = 0.0;
    double u_start = 0.0;
    double v_start = 0.0;
    double spacing = 0.0;
    double phase_u = 0.0;
    double phase_v = 0.0;
    size_t u_count = 0;
    size_t v_count = 0;
    size_t ray_count = 0;
};

struct GridAccumulator {
    Run *run = NULL;
    const GridView *grid = NULL;
    std::map<const struct region *, Metric> regions;
    std::vector<Issue> issues;
    std::map<std::string, std::pair<size_t, size_t>> groups;
    std::set<std::string> bad_materials;
    double view_volume[3] = {0.0, 0.0, 0.0};
    double view_mass[3] = {0.0, 0.0, 0.0};
    double cell_area = 0.0;
    double cell_u_width = 0.0;
    double cell_v_width = 0.0;
    double cell_covariance[6] = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
    size_t ray_count = 0;
    size_t ray_id = 0;
    int view = 0;
    std::vector<PlotSample> plot_samples;
};

struct GridWorker {
    struct resource resource;
    GridAccumulator accumulator;
    bool active = false;
};

struct GridParallelState {
    const GridView *grid = NULL;
    Run *run = NULL;
    std::vector<GridWorker> *workers = NULL;
    std::atomic<size_t> next;
    size_t end = 0;
    size_t ray_id_base = 0;
    int view = 0;
};

static void
record_grid_issue(GridAccumulator *accumulator, const char *type,
    const struct region *first, const struct region *second, double depth,
    const point_t start, const point_t end, const struct xray *ray,
    const fastf_t *plot_end = NULL)
{
    const Issue issue = make_issue(type, first, second, depth, start, end,
	ray, accumulator->ray_id, plot_end);
    store_issue(accumulator->issues, accumulator->groups,
	!accumulator->run->opts.json_path.empty(), issue);
    const int category = issue_plot_category(type);
    if (plot_enabled(*accumulator->run) &&
	plot_category_requested(*accumulator->run, category))
	accumulator->plot_samples.push_back(grid_issue_plot_sample(issue,
	    accumulator->grid->u, accumulator->grid->v,
	    accumulator->cell_u_width, accumulator->cell_v_width,
	    accumulator->view));
}

static int
grid_overlap(struct application *ap, struct partition *part,
	     struct region *first, struct region *second,
	     struct partition *head)
{
    GridAccumulator *accumulator = static_cast<GridAccumulator *>(ap->a_uptr);
    Run *run = accumulator->run;
    if (first->reg_aircode && !second->reg_aircode) return 2;
    if (second->reg_aircode && !first->reg_aircode) return 1;
    const double depth = part->pt_outhit->hit_dist - part->pt_inhit->hit_dist;
    if ((run->opts.checks & OVERLAPS) && depth > run->opts.tolerance) {
	point_t start, end;
	VJOIN1(start, ap->a_ray.r_pt, part->pt_inhit->hit_dist, ap->a_ray.r_dir);
	VJOIN1(end, ap->a_ray.r_pt, part->pt_outhit->hit_dist, ap->a_ray.r_dir);
	record_grid_issue(accumulator, "overlap", first, second,
	    depth, start, end, &ap->a_ray);
    }
    /* Match Crofton and ordinary librt tracing: selecting a different region
     * here creates artificial interfaces and changes measured surface area. */
    return rt_defoverlap(ap, part, first, second, head);
}

static bool
exposed_air_boundary(double gap_before, double gap_after, double tolerance)
{
    return gap_before > tolerance || gap_after > tolerance;
}

static int
grid_hit(struct application *ap, struct partition *head,
	 struct seg *UNUSED(segs))
{
    GridAccumulator *accumulator = static_cast<GridAccumulator *>(ap->a_uptr);
    Run *run = accumulator->run;
    const int view = accumulator->view;
    const double cell_area = accumulator->cell_area;
    const struct partition *previous = NULL;
    for (struct partition *part = head->pt_forw; part != head; part = part->pt_forw) {
	const struct region *region = part->pt_regionp;
	const double depth = part->pt_outhit->hit_dist - part->pt_inhit->hit_dist;
	if (depth <= 0.0) continue;
	point_t in_point, out_point;
	VJOIN1(in_point, ap->a_ray.r_pt, part->pt_inhit->hit_dist, ap->a_ray.r_dir);
	VJOIN1(out_point, ap->a_ray.r_pt, part->pt_outhit->hit_dist, ap->a_ray.r_dir);
	if (previous) {
	    point_t previous_out;
	    VJOIN1(previous_out, ap->a_ray.r_pt,
		previous->pt_outhit->hit_dist, ap->a_ray.r_dir);
	    const double gap = part->pt_inhit->hit_dist - previous->pt_outhit->hit_dist;
	    if ((run->opts.checks & GAPS) && gap > run->opts.tolerance) {
		const bool same_region = previous->pt_regionp == region;
		record_grid_issue(accumulator,
		    same_region ? "internal-void" : "gap",
		    previous->pt_regionp, same_region ? NULL : region,
		    gap, previous_out, in_point, &ap->a_ray);
	    }
	    if ((run->opts.checks & ADJACENT_AIR) &&
		previous->pt_regionp->reg_aircode && region->reg_aircode &&
		previous->pt_regionp->reg_aircode != region->reg_aircode &&
		gap <= run->opts.tolerance) {
		    point_t adjacent_end;
		    VJOIN1(adjacent_end, in_point,
			ADJACENT_AIR_PLOT_FRACTION * depth, ap->a_ray.r_dir);
		    record_grid_issue(accumulator, "adjacent-air",
			previous->pt_regionp, region, gap, previous_out, in_point,
			&ap->a_ray, adjacent_end);
	    }
	}
	const struct partition *next = part->pt_forw;
	if ((run->opts.checks & EXPOSED_AIR) && region->reg_aircode &&
	    exposed_air_boundary(previous ?
		part->pt_inhit->hit_dist - previous->pt_outhit->hit_dist : INFINITY,
		next != head ? next->pt_inhit->hit_dist - part->pt_outhit->hit_dist : INFINITY,
		run->opts.tolerance))
	    record_grid_issue(accumulator, "exposed-air", region, NULL,
		depth, in_point, out_point, &ap->a_ray);
	previous = part;
	if (!run->opts.include_air && region->reg_aircode) continue;
	if (plot_enabled(*run) && (run->opts.measures & VOLUME)) {
	    PlotSample sample;
	    sample.category = ANALYZE_GQA_PLOT_VOLUME;
	    sample.direction = view;
	    sample.first_bit = region->reg_bit;
	    sample.first_instance = region->reg_instnum;
	    sample.severity = depth;
	    sample.start = {{in_point[X], in_point[Y], in_point[Z]}};
	    sample.end = {{out_point[X], out_point[Y], out_point[Z]}};
	    VMOVE(sample.u.data(), accumulator->grid->u);
	    VMOVE(sample.v.data(), accumulator->grid->v);
	    sample.u_width = accumulator->cell_u_width;
	    sample.v_width = accumulator->cell_v_width;
	    sample.ray_id = accumulator->ray_id;
	    sample.exact_footprint = true;
	    accumulator->plot_samples.push_back(sample);
	}
	const double volume = depth * cell_area / 3.0;
	const double mass = volume * density_for(run,
	    accumulator->bad_materials, region);
	Metric &metric = accumulator->regions[region];
	accumulate_segment(metric, volume, mass, in_point, out_point,
	    accumulator->cell_covariance);
	accumulator->view_volume[view] += depth * cell_area;
	accumulator->view_mass[view] += mass * 3.0;
	if (run->opts.measures & AREA) {
	    /* A view's hit density is proportional to |n dot direction|.
	     * Dividing by the sum for the orthonormal triad apportions each
	     * surface once across the three grids. */
	    vect_t normal;
	    struct soltab *in_solid = part->pt_inseg->seg_stp;
	    struct soltab *out_solid = part->pt_outseg->seg_stp;
	    RT_HIT_NORMAL(normal, part->pt_inhit, in_solid, &ap->a_ray, part->pt_inflip);
	    double in_den = 0.0;
	    for (int i = 0; i < 3; i++)
		in_den += std::fabs(VDOT(normal, run->grid_directions[i].data()));
	    if (in_den > SMALL_FASTF) metric.area += cell_area / in_den;
	    RT_HIT_NORMAL(normal, part->pt_outhit, out_solid, &ap->a_ray, part->pt_outflip);
	    double out_den = 0.0;
	    for (int i = 0; i < 3; i++)
		out_den += std::fabs(VDOT(normal, run->grid_directions[i].data()));
	    if (out_den > SMALL_FASTF) metric.area += cell_area / out_den;
	}
    }
    return 1;
}

static int
grid_miss(struct application *UNUSED(ap))
{
    return 0;
}

static double
fractional_part(double value)
{
    return value - std::floor(value);
}

static void
setup_grid_directions(Run &run)
{
    if (run.opts.sampler == GRID_AXIS) return;

    const double azimuth = run.opts.azimuth_degrees * DEG2RAD;
    const double elevation = run.opts.elevation_degrees * DEG2RAD;
    vect_t first, second, third;
    VSET(first, std::cos(elevation) * std::cos(azimuth),
	std::cos(elevation) * std::sin(azimuth), std::sin(elevation));
    VUNITIZE(first);
    bn_vec_perp(second, first);
    VUNITIZE(second);
    VCROSS(third, first, second);
    VUNITIZE(third);
    for (int coordinate = 0; coordinate < 3; coordinate++) {
	run.grid_directions[0][coordinate] = first[coordinate];
	run.grid_directions[1][coordinate] = second[coordinate];
	run.grid_directions[2][coordinate] = third[coordinate];
    }
}

static bool
setup_grid_view(GridView &grid, const Run &run, int view, size_t level,
    double spacing)
{
    VADD2SCALE(grid.center, run.grid_min, run.grid_max, 0.5);
    VMOVE(grid.direction, run.grid_directions[view].data());
    VMOVE(grid.u, run.grid_directions[(view + 1) % 3].data());
    VMOVE(grid.v, run.grid_directions[(view + 2) % 3].data());
    grid.spacing = spacing;
    if (run.opts.sampler == GRID_ROTATED) {
	/* Changing the phase avoids repeatedly sampling the same lattice
	 * alignment at every refinement.  These reproducible toroidal shifts
	 * are motivated by Cranley and Patterson, "Randomization of Number
	 * Theoretic Methods for Multiple Integration" (1976),
	 * https://doi.org/10.1137/0713071.  They are deterministic here and do
	 * not imply that paper's randomized-error guarantees. */
	grid.phase_u = fractional_part((level + 1) * GRID_PHASE_U_INCREMENT +
	    (view + 1) * GRID_PHASE_V_INCREMENT);
	grid.phase_v = fractional_part((level + 1) * GRID_PHASE_V_INCREMENT +
	    (view + 1) * GRID_PHASE_U_INCREMENT);
    }

    grid.direction_min = grid.u_min = grid.v_min =
	std::numeric_limits<double>::infinity();
    grid.u_max = grid.v_max = -std::numeric_limits<double>::infinity();
    for (int x = 0; x < 2; x++) {
	for (int y = 0; y < 2; y++) {
	    for (int z = 0; z < 2; z++) {
		point_t corner;
		VSET(corner, x ? run.grid_max[X] : run.grid_min[X],
		    y ? run.grid_max[Y] : run.grid_min[Y],
		    z ? run.grid_max[Z] : run.grid_min[Z]);
		vect_t delta;
		VSUB2(delta, corner, grid.center);
		grid.direction_min = std::min(grid.direction_min,
		    VDOT(delta, grid.direction));
		const double projected_u = VDOT(delta, grid.u);
		const double projected_v = VDOT(delta, grid.v);
		grid.u_min = std::min(grid.u_min, projected_u);
		grid.u_max = std::max(grid.u_max, projected_u);
		grid.v_min = std::min(grid.v_min, projected_v);
		grid.v_max = std::max(grid.v_max, projected_v);
	    }
	}
    }
    grid.u_start = grid.u_min - grid.phase_u * spacing;
    grid.v_start = grid.v_min - grid.phase_v * spacing;
    const double u_samples = std::ceil((grid.u_max - grid.u_start) / spacing);
    const double v_samples = std::ceil((grid.v_max - grid.v_start) / spacing);
    bool invalid = !std::isfinite(u_samples) || !std::isfinite(v_samples) ||
	u_samples < 1.0 || v_samples < 1.0 ||
	u_samples >= static_cast<double>(SIZE_MAX) ||
	v_samples >= static_cast<double>(SIZE_MAX);
    if (!invalid) {
	grid.u_count = static_cast<size_t>(u_samples);
	grid.v_count = static_cast<size_t>(v_samples);
	invalid = grid.u_count > SIZE_MAX / grid.v_count;
    }
    if (invalid) return false;
    grid.ray_count = grid.u_count * grid.v_count;
    return true;
}

static void
grid_cell(const GridView &grid, size_t index, struct xray &ray,
    double &area, double covariance[6], double &u_width, double &v_width)
{
    const size_t u_index = index / grid.v_count;
    const size_t v_index = index % grid.v_count;
    const double cell_u_min = std::max(grid.u_min,
	grid.u_start + u_index * grid.spacing);
    const double cell_u_max = std::min(grid.u_max,
	grid.u_start + (u_index + 1) * grid.spacing);
    const double cell_v_min = std::max(grid.v_min,
	grid.v_start + v_index * grid.spacing);
    const double cell_v_max = std::min(grid.v_max,
	grid.v_start + (v_index + 1) * grid.spacing);
    u_width = cell_u_max - cell_u_min;
    v_width = cell_v_max - cell_v_min;
    const double u_coordinate = 0.5 * (cell_u_min + cell_u_max);
    const double v_coordinate = 0.5 * (cell_v_min + cell_v_max);
    /* A coarse grid still traces close to the model.  Using its spacing as
     * the backoff can lose the entire chord to distance cancellation. */
    const double backoff = std::max(BN_TOL_DIST, -grid.direction_min);
    VJOIN3(ray.r_pt, grid.center, u_coordinate, grid.u,
	v_coordinate, grid.v, grid.direction_min - backoff,
	grid.direction);
    VMOVE(ray.r_dir, grid.direction);
    area = u_width * v_width;
    const double u_variance = u_width * u_width / 12.0;
    const double v_variance = v_width * v_width / 12.0;
    covariance[0] = u_variance * grid.u[X] * grid.u[X] +
	v_variance * grid.v[X] * grid.v[X];
    covariance[1] = u_variance * grid.u[Y] * grid.u[Y] +
	v_variance * grid.v[Y] * grid.v[Y];
    covariance[2] = u_variance * grid.u[Z] * grid.u[Z] +
	v_variance * grid.v[Z] * grid.v[Z];
    covariance[3] = u_variance * grid.u[X] * grid.u[Y] +
	v_variance * grid.v[X] * grid.v[Y];
    covariance[4] = u_variance * grid.u[X] * grid.u[Z] +
	v_variance * grid.v[X] * grid.v[Z];
    covariance[5] = u_variance * grid.u[Y] * grid.u[Z] +
	v_variance * grid.v[Y] * grid.v[Z];
}

static void
grid_worker(int cpu, void *data)
{
    GridParallelState *state = static_cast<GridParallelState *>(data);
    if (cpu < 0 || cpu >= MAX_PSW) return;
    GridWorker &worker = state->workers->at(static_cast<size_t>(cpu));
    GridAccumulator &accumulator = worker.accumulator;
    if (!worker.active) {
	worker.active = true;
	accumulator.run = state->run;
	memset(&worker.resource, 0, sizeof(worker.resource));
	rt_init_resource(&worker.resource, cpu, state->run->rtip);
    }
    accumulator.view = state->view;
    accumulator.grid = state->grid;
    struct application ap;
    RT_APPLICATION_INIT(&ap);
    ap.a_rt_i = accumulator.run->rtip;
    ap.a_resource = &worker.resource;
    ap.a_uptr = &accumulator;
    ap.a_hit = grid_hit;
    ap.a_miss = grid_miss;
    ap.a_overlap = grid_overlap;
    ap.a_logoverlap = rt_silent_logoverlap;
    while (true) {
	const size_t begin = state->next.fetch_add(GRID_WORK_CHUNK_RAYS);
	if (begin >= state->end) break;
	const size_t end = std::min(begin + GRID_WORK_CHUNK_RAYS, state->end);
	for (size_t index = begin; index < end; index++) {
	    grid_cell(*state->grid, index, ap.a_ray, accumulator.cell_area,
		accumulator.cell_covariance, accumulator.cell_u_width,
		accumulator.cell_v_width);
	    accumulator.ray_id = state->ray_id_base + index;
	    rt_shootray(&ap);
	    accumulator.ray_count++;
	}
    }
}

static size_t
grid_accumulated_rays(const std::vector<GridWorker> &workers)
{
    size_t rays = 0;
    for (const auto &worker : workers)
	rays += worker.accumulator.ray_count;
    return rays;
}

static std::array<double, 3>
grid_accumulated_view_volumes(const std::vector<GridWorker> &workers)
{
    std::array<double, 3> volumes = {{0.0, 0.0, 0.0}};
    for (const auto &worker : workers) {
	for (int view = 0; view < 3; view++)
	    volumes[view] += worker.accumulator.view_volume[view];
    }
    return volumes;
}

static void
collect_grid_plot_samples(Run &run, std::vector<GridWorker> &workers)
{
    for (auto &worker : workers) {
	std::vector<PlotSample> &samples = worker.accumulator.plot_samples;
	run.pending_plot_samples.insert(run.pending_plot_samples.end(),
	    std::make_move_iterator(samples.begin()),
	    std::make_move_iterator(samples.end()));
	samples.clear();
    }
}

static void
merge_grid_issues(Run &run, const GridAccumulator &accumulator)
{
    run.bad_materials.insert(accumulator.bad_materials.begin(),
	accumulator.bad_materials.end());
    if (!run.opts.json_path.empty()) {
	for (const auto &issue : accumulator.issues)
	    store_issue(run.issues, run.groups, true, issue);
	return;
    }
    for (const auto &item : accumulator.groups) {
	const Issue &example = accumulator.issues[item.second.second];
	auto &destination = run.groups[item.first];
	if (!destination.first) {
	    destination.second = run.issues.size();
	    run.issues.push_back(example);
	} else if (example.depth > run.issues[destination.second].depth) {
	    run.issues[destination.second] = example;
	}
	destination.first += item.second.first;
    }
}

static void
merge_grid_measurements(Run &run, const std::vector<GridWorker> &workers)
{
    reset_measurements(run);
    for (const auto &worker : workers) {
	const GridAccumulator &accumulator = worker.accumulator;
	for (const auto &item : accumulator.regions)
	    add_metric(run.regions[item.first], item.second);
	for (int view = 0; view < 3; view++) {
	    run.view_volume[view] += accumulator.view_volume[view];
	    run.view_mass[view] += accumulator.view_mass[view];
	}
    }
    for (int view = 0; view < 3; view++) {
	run.model_volume += run.view_volume[view] / 3.0;
	run.model_mass += run.view_mass[view] / 3.0;
    }
    for (const auto &item : run.regions)
	run.model_area += item.second.area;
}

static void
report_grid_progress(Run &run, size_t level, double spacing, int view,
    size_t pass_rays, size_t pass_total,
    const std::vector<GridWorker> &workers)
{
    if (!run.report_progress) return;
    const int64_t now_us = bu_gettime();
    if (run.last_progress_us &&
	static_cast<double>(now_us - run.last_progress_us) / 1000.0 <
	    PROGRESS_INTERVAL_MS) return;
    run.last_progress_us = now_us;
    const double total_elapsed_ms = elapsed_ms(run.analysis_start_us);
    const double rays_per_second = total_elapsed_ms > 0.0 ?
	1000.0 * run.ray_id / total_elapsed_ms : 0.0;
    const std::array<double, 3> volumes =
	grid_accumulated_view_volumes(workers);
    char message[768] = {0};
    snprintf(message, sizeof(message),
	"gqa grid progress: %.1f s, level %zu, spacing %.9g mm, "
	"view %d/3, %zu/%zu pass rays, %zu total rays, %.3g rays/s, "
	"view volumes [%.9g, %.9g, %.9g] mm^3",
	total_elapsed_ms / 1000.0, level, spacing, view + 1, pass_rays,
	pass_total, run.ray_id, rays_per_second, volumes[0], volumes[1],
	volumes[2]);
    run.report_progress(message, run.progress_data);
}

enum GridPassStatus { GRID_PASS_ERROR, GRID_PASS_COMPLETE, GRID_PASS_TIME };

static GridPassStatus
run_grid_pass(Run &run, size_t level, double spacing, GridPass &pass)
{
    if (plot_enabled(run) && run.opts.plot_mode == PLOT_REPRESENTATIVE)
	run.plot_representatives.clear();
    GridView views[3];
    size_t pass_total = 0;
    for (int view = 0; view < 3; view++) {
	if (!setup_grid_view(views[view], run, view, level, spacing) ||
	    views[view].ray_count > SIZE_MAX - pass_total) {
	    bu_vls_printf(run.result,
		"Grid dimensions are invalid; increase --spacing.\n");
	    return GRID_PASS_ERROR;
	}
	pass_total += views[view].ray_count;
	pass.phase_u[view] = views[view].phase_u;
	pass.phase_v[view] = views[view].phase_v;
    }

    size_t parallel_count = std::max(static_cast<size_t>(1), bu_avail_cpus());
    parallel_count = std::min(parallel_count,
	static_cast<size_t>(MAX_PSW - 1));
    std::vector<GridWorker> workers(MAX_PSW);

    const size_t initial_ray_count = run.ray_id;
    size_t view_ray_offset = 0;
    GridPassStatus status = GRID_PASS_COMPLETE;
    for (int view = 0; view < 3 && status == GRID_PASS_COMPLETE; view++) {
	for (size_t begin = 0; begin < views[view].ray_count;
	     begin += GRID_PARALLEL_BATCH_RAYS) {
	    GridParallelState state;
	    state.grid = &views[view];
	    state.run = &run;
	    state.workers = &workers;
	    state.end = std::min(begin + GRID_PARALLEL_BATCH_RAYS,
		views[view].ray_count);
	    state.next.store(begin);
	    state.ray_id_base = initial_ray_count + view_ray_offset;
	    state.view = view;
	    const size_t work_chunks = (state.end - begin +
		GRID_WORK_CHUNK_RAYS - 1) / GRID_WORK_CHUNK_RAYS;
	    bu_parallel(grid_worker, std::min(parallel_count, work_chunks), &state);
	    collect_grid_plot_samples(run, workers);
	    publish_plot(run, false, false);
	    const size_t accumulated = grid_accumulated_rays(workers);
	    run.ray_id = initial_ray_count + accumulated;
	    report_grid_progress(run, level, spacing, view, accumulated,
		pass_total, workers);
	    if (run.deadline_us && remaining_deadline_ms(run) <= 0.0 &&
		(state.end < views[view].ray_count || view < 2)) {
		status = GRID_PASS_TIME;
		break;
	    }
	}
	view_ray_offset += views[view].ray_count;
    }

    for (const auto &worker : workers)
	merge_grid_issues(run, worker.accumulator);
    if (status == GRID_PASS_COMPLETE)
	merge_grid_measurements(run, workers);
    else {
	run.discarded_grid_rays += run.ray_id - initial_ray_count;
	if (plot_enabled(run) && run.opts.plot_mode == PLOT_REPRESENTATIVE)
	    run.plot_representatives = run.completed_plot_representatives;
    }

    for (size_t i = 0; i < workers.size(); i++) {
	if (workers[i].active &&
	    workers[i].resource.re_magic == RESOURCE_MAGIC) {
	    rt_clean_resource_basic(run.rtip, &workers[i].resource);
	    BU_PTBL_SET(&run.rtip->rti_resources, i, NULL);
	}
    }
    pass.spacing = spacing;
    pass.ray_count = run.ray_id - initial_ray_count;
    if (status == GRID_PASS_COMPLETE && plot_enabled(run) &&
	run.opts.plot_mode == PLOT_REPRESENTATIVE)
	run.completed_plot_representatives = run.plot_representatives;
    publish_plot(run, true, false);
    return status;
}

static void
reset_measurements(Run &run)
{
    run.model_volume = 0.0;
    run.model_mass = 0.0;
    run.model_area = 0.0;
    run.observed_stability = 0.0;
    run.observed_stability_evaluated = false;
    for (int axis = 0; axis < 3; axis++) {
        run.view_volume[axis] = 0.0;
        run.view_mass[axis] = 0.0;
    }
    for (auto &item : run.regions)
        item.second = Metric();
}

static bool
run_grid(Run &run)
{
    setup_grid_directions(run);
    const size_t maximum_level = run.opts.refine_set ?
	run.opts.refine_levels :
	((run.opts.time_ms > 0.0 || run.opts.stability > 0.0) ?
	    MAX_GRID_REFINEMENT_LEVELS : 0);
    double spacing = run.opts.spacing;
    for (size_t level = 0; level <= maximum_level; level++) {
	GridPass pass;
	const int64_t pass_start_us = bu_gettime();
	const GridPassStatus status = run_grid_pass(run, level, spacing, pass);
	pass.elapsed_time_ms = elapsed_ms(pass_start_us);
	if (status == GRID_PASS_ERROR) return false;
	if (status == GRID_PASS_TIME) {
	    run.grid_stop_reason = GRID_STOP_TIME;
	    run.deadline_hit = true;
	    if (run.grid_passes.empty()) {
		bu_vls_printf(run.result,
		    "Grid deadline expired before one complete pass.\n");
		return false;
	    }
	    break;
	}
	pass.volume = run.model_volume;
	pass.mass = run.model_mass;
	pass.area = run.model_area;
	for (const auto &item : run.regions)
	    add_metric(pass.metric, item.second);
	for (int view = 0; view < 3; view++)
	    pass.view_volume[view] = run.view_volume[view];
	double minimum_radius = std::numeric_limits<double>::infinity();
	double maximum_radius = 0.0;
	for (double volume : pass.view_volume) {
	    const double radius = volume > 0.0 ?
		std::cbrt(3.0 * volume / (4.0 * M_PI)) : 0.0;
	    minimum_radius = std::min(minimum_radius, radius);
	    maximum_radius = std::max(maximum_radius, radius);
	}
	pass.directional_spread = maximum_radius - minimum_radius;
	if (!run.grid_passes.empty()) {
	    const GridPass &previous = run.grid_passes.back();
	    double stability = 0.0;
	    bool stability_evaluated = true;
	    if (run.opts.measures & AREA) {
		const double current_radius = pass.area > 0.0 ?
		    std::sqrt(pass.area / (4.0 * M_PI)) : 0.0;
		const double previous_radius = previous.area > 0.0 ?
		    std::sqrt(previous.area / (4.0 * M_PI)) : 0.0;
		stability = std::fabs(current_radius - previous_radius);
	    }
	    if (run.opts.measures & VOLUME) {
		const double current_radius = pass.volume > 0.0 ?
		    std::cbrt(3.0 * pass.volume / (4.0 * M_PI)) : 0.0;
		const double previous_radius = previous.volume > 0.0 ?
		    std::cbrt(3.0 * previous.volume / (4.0 * M_PI)) : 0.0;
		stability = std::max(stability,
		    std::fabs(current_radius - previous_radius));
	    }
	    if (run.opts.measures & (MASS | CENTROID | MOMENTS | VOLUME_CENTROID)) {
		double measurement_change = 0.0;
		if (measurement_stability(measurement_change, pass.metric,
			previous.metric, run.opts.measures))
		    stability = std::max(stability, measurement_change);
		else
		    stability_evaluated = false;
	    }
	    pass.refinement_stability = stability;
	    pass.refinement_evaluated = stability_evaluated;
	    if (run.opts.stability > 0.0 &&
		stability_evaluated &&
		stability <= run.opts.stability &&
		pass.directional_spread <= run.opts.stability &&
		pass.ray_count > previous.ray_count &&
		std::all_of(run.regions.begin(), run.regions.end(),
		    [&run](const auto &item) {
			return (!run.opts.include_air && item.first->reg_aircode) ||
			    item.second.hits > 0;
		    }))
		pass.stable_intervals = previous.stable_intervals + 1;
	}
	run.grid_passes.push_back(pass);
	run.observed_stability = std::max(pass.refinement_stability,
	    pass.directional_spread);
	run.observed_stability_evaluated = pass.refinement_evaluated;
	if (pass.stable_intervals >= GRID_STABLE_INTERVALS) {
	    run.grid_stop_reason = GRID_STOP_STABILITY;
	    break;
	}
	if (level == maximum_level) {
	    run.grid_stop_reason = run.opts.refine_set ?
		GRID_STOP_REFINEMENT_LIMIT : GRID_STOP_MAX_LEVELS;
	    break;
	}

	double next_spacing = spacing * 0.5;
	if (run.deadline_us) {
	    const double remaining_ms = remaining_deadline_ms(run);
	    if (remaining_ms <= 0.0 || pass.elapsed_time_ms <= 0.0) {
		run.grid_stop_reason = GRID_STOP_TIME;
		run.deadline_hit = remaining_ms <= 0.0;
		break;
	    }
	    const double throughput = pass.ray_count / pass.elapsed_time_ms;
	    const double affordable_rays = throughput * remaining_ms *
		GRID_DEADLINE_UTILIZATION;
	    const double minimum_refinement_rays = pass.ray_count *
		MIN_GRID_REFINEMENT_FACTOR * MIN_GRID_REFINEMENT_FACTOR;
	    if (affordable_rays < minimum_refinement_rays) {
		run.grid_stop_reason = GRID_STOP_TIME;
		run.deadline_limited = true;
		break;
	    }
	    const double half_spacing_rays = 4.0 * pass.ray_count;
	    if (affordable_rays < half_spacing_rays) {
		next_spacing = spacing *
		    std::sqrt(pass.ray_count / affordable_rays);
		next_spacing = std::max(spacing * 0.5,
		    std::min(spacing / MIN_GRID_REFINEMENT_FACTOR,
			next_spacing));
		run.deadline_limited = true;
	    }
	}
	spacing = next_spacing;
    }
    return true;
}

static void
append_crofton_volume_plot(Run &run,
    const struct rt_crofton_segment &segment)
{
    if (!plot_enabled(run) || !(run.opts.measures & VOLUME)) return;
    PlotSample sample;
    sample.category = ANALYZE_GQA_PLOT_VOLUME;
    sample.direction = plot_direction(segment.ray_direction);
    sample.first_bit = segment.region->reg_bit;
    sample.first_instance = segment.region->reg_instnum;
    sample.severity = segment.thickness;
    sample.start = {{segment.in_point[X], segment.in_point[Y],
	segment.in_point[Z]}};
    sample.end = {{segment.out_point[X], segment.out_point[Y],
	segment.out_point[Z]}};
    sample.ray_id = segment.ray_id;
    set_plot_basis(sample, segment.ray_direction);
    run.pending_plot_samples.push_back(sample);
}

static void
visit_segment(const struct rt_crofton_segment *segment, void *data)
{
    Run *run = static_cast<Run *>(data);
    const struct region *region = segment->region;
    if (!region) return;
    static const double no_transverse_variance[6] =
	{0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
    const double thickness = segment->thickness;
    if (!run->opts.include_air && region->reg_aircode) return;
    append_crofton_volume_plot(*run, *segment);
    Metric &metric = run->regions[region];
    const double weight = segment->sampling_area;
    accumulate_segment(metric, weight * thickness,
	weight * thickness * density_for(run, region), segment->in_point,
	segment->out_point, no_transverse_variance);
    metric.area += 4.0 * weight;
}

static bool
line_box_interval(const point_t origin, const vect_t direction,
    const point_t box_min, const point_t box_max,
    double &near_distance, double &far_distance)
{
    near_distance = -INFINITY;
    far_distance = INFINITY;
    for (int axis = 0; axis < 3; axis++) {
        if (ZERO(direction[axis])) {
            if (origin[axis] < box_min[axis] ||
                origin[axis] > box_max[axis]) return false;
            continue;
        }
        double t1 = (box_min[axis] - origin[axis]) / direction[axis];
        double t2 = (box_max[axis] - origin[axis]) / direction[axis];
        if (t1 > t2) std::swap(t1, t2);
        near_distance = std::max(near_distance, t1);
        far_distance = std::min(far_distance, t2);
    }
    return far_distance > near_distance;
}

static double
ray_box_chord(const struct rt_crofton_ray *ray, const point_t box_min,
    const point_t box_max)
{
    double near_distance, far_distance;
    return line_box_interval(ray->origin, ray->direction, box_min, box_max,
        near_distance, far_distance) ? far_distance - near_distance : 0.0;
}

static void
visit_ray(const struct rt_crofton_ray *ray, void *data)
{
    Run *run = static_cast<Run *>(data);
    static const double no_transverse_variance[6] =
	{0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
    run->ray_id = ray->ray_id;
    if (run->collect_box) {
        const double chord = ray_box_chord(ray, run->box_min, run->box_max);
        run->box_rays++;
        if (chord > 0.0) {
            run->box_chord += chord;
            run->box_crossings += 2;
            size_t direction = 0;
            if (fabs(ray->direction[Y]) > fabs(ray->direction[X])) direction = 1;
            if (fabs(ray->direction[Z]) > fabs(ray->direction[direction])) direction = 2;
            run->box_direction_rays[direction]++;
        }
    }
    struct xray sampled_ray;
    VMOVE(sampled_ray.r_pt, ray->origin);
    VMOVE(sampled_ray.r_dir, ray->direction);
    const struct rt_crofton_segment *previous = NULL;
    for (size_t i = 0; i < ray->segment_count; i++) {
	const struct rt_crofton_segment *segment = &ray->segments[i];
	const struct region *region = segment->region;
	if (!region) continue;
	const double thickness = segment->thickness;
	if (run->opts.include_air || !region->reg_aircode) {
	    append_crofton_volume_plot(*run, *segment);
	    Metric &metric = run->regions[region];
	    const double weight = segment->sampling_area;
	    accumulate_segment(metric, weight * thickness,
		weight * thickness * density_for(run, region), segment->in_point,
		segment->out_point, no_transverse_variance);
	    metric.area += 4.0 * weight;
	}
	if (previous && previous->region) {
	    const double gap = segment->in_distance - previous->out_distance;
	    if ((run->opts.checks & GAPS) && gap > run->opts.tolerance) {
		const bool same_region = previous->region == region;
		record_issue(run, same_region ? "internal-void" : "gap",
		    previous->region, same_region ? NULL : region, gap,
		    previous->out_point, segment->in_point, &sampled_ray,
		    ray->ray_id);
	    } else if ((run->opts.checks & ADJACENT_AIR) &&
		previous->region->reg_aircode && region->reg_aircode &&
		previous->region->reg_aircode != region->reg_aircode &&
		gap <= run->opts.tolerance) {
		point_t adjacent_end;
		VJOIN1(adjacent_end, segment->in_point,
		    ADJACENT_AIR_PLOT_FRACTION * thickness,
		    ray->direction);
		record_issue(run, "adjacent-air", previous->region, region, gap,
		    previous->out_point, segment->in_point, &sampled_ray,
		    ray->ray_id, adjacent_end);
	    }
	}
	const struct rt_crofton_segment *next = i + 1 < ray->segment_count ?
	    &ray->segments[i + 1] : NULL;
	if ((run->opts.checks & EXPOSED_AIR) && region->reg_aircode &&
	    exposed_air_boundary(previous ?
		segment->in_distance - previous->out_distance : INFINITY,
		next ? next->in_distance - segment->out_distance : INFINITY,
		run->opts.tolerance))
	    record_issue(run, "exposed-air", region, NULL, thickness,
		segment->in_point, segment->out_point, &sampled_ray, ray->ray_id);
	previous = segment;
    }
}

static void
visit_invalid(const struct rt_crofton_invalid_ray *ray, void *data)
{
    Run *run = static_cast<Run *>(data);
    run->invalid_rays.push_back({
        {"ray_id", ray->ray_id},
        {"origin_mm", {ray->origin[0], ray->origin[1], ray->origin[2]}},
        {"direction", {ray->direction[0], ray->direction[1], ray->direction[2]}},
        {"in_distance_mm", ray->in_distance},
        {"out_distance_mm", ray->out_distance},
        {"thickness_mm", ray->thickness},
        {"region", ray->region ? ray->region->reg_name : ""},
        {"reason", ray->reason ? ray->reason : "unknown"}});
}

static std::vector<OverlapCandidate>
find_overlap_candidates(struct rt_i *rtip, double tolerance)
{
    std::vector<struct region *> regions;
    RTree<size_t, double, 3> index;
    struct region *region;
    for (BU_LIST_FOR (region, region, &rtip->HeadRegion)) {
        vect_t min, max;
        if (!region->reg_treetop || rt_bound_tree(region->reg_treetop, min, max) < 0)
            continue;
        if (!std::isfinite(min[X]) || !std::isfinite(min[Y]) || !std::isfinite(min[Z]) ||
            !std::isfinite(max[X]) || !std::isfinite(max[Y]) || !std::isfinite(max[Z]) ||
            min[X] > max[X] || min[Y] > max[Y] || min[Z] > max[Z])
            continue;
        const size_t id = regions.size();
        regions.push_back(region);
        double rmin[3] = {min[X] - tolerance, min[Y] - tolerance, min[Z] - tolerance};
        double rmax[3] = {max[X] + tolerance, max[Y] + tolerance, max[Z] + tolerance};
        index.Insert(rmin, rmax, id);
    }

    std::vector<OverlapCandidate> candidates;
    for (size_t i = 0; i < regions.size(); i++) {
        vect_t first_min, first_max;
        if (rt_bound_tree(regions[i]->reg_treetop, first_min, first_max) < 0)
            continue;
        double query_min[3] = {first_min[X] - tolerance, first_min[Y] - tolerance,
                               first_min[Z] - tolerance};
        double query_max[3] = {first_max[X] + tolerance, first_max[Y] + tolerance,
                               first_max[Z] + tolerance};
        index.Search(query_min, query_max,
            [&](const size_t &j, void *) {
                if (j <= i) return true;
                vect_t second_min, second_max;
                if (rt_bound_tree(regions[j]->reg_treetop, second_min, second_max) < 0)
                    return true;
                OverlapCandidate candidate;
                candidate.first = regions[i];
                candidate.second = regions[j];
                VSET(candidate.min,
                    std::max(first_min[X], second_min[X]),
                    std::max(first_min[Y], second_min[Y]),
                    std::max(first_min[Z], second_min[Z]));
                VSET(candidate.max,
                    std::min(first_max[X], second_max[X]),
                    std::min(first_max[Y], second_max[Y]),
                    std::min(first_max[Z], second_max[Z]));
                if (candidate.min[X] < candidate.max[X] &&
                    candidate.min[Y] < candidate.max[Y] &&
                    candidate.min[Z] < candidate.max[Z]) {
                    candidate.volume = (candidate.max[X] - candidate.min[X]) *
                        (candidate.max[Y] - candidate.min[Y]) *
                        (candidate.max[Z] - candidate.min[Z]);
                    candidates.push_back(candidate);
                }
                return true;
            }, NULL);
    }
    std::sort(candidates.begin(), candidates.end(),
        [](const OverlapCandidate &left, const OverlapCandidate &right) {
            if (left.volume > right.volume) return true;
            if (left.volume < right.volume) return false;
            const int first_name = bu_strcmp(left.first->reg_name,
                right.first->reg_name);
            if (first_name) return first_name < 0;
            if (left.first->reg_bit != right.first->reg_bit)
                return left.first->reg_bit < right.first->reg_bit;
            const int second_name = bu_strcmp(left.second->reg_name,
                right.second->reg_name);
            if (second_name) return second_name < 0;
            return left.second->reg_bit < right.second->reg_bit;
        });
    return candidates;
}

static void
visit_overlap(const struct rt_crofton_overlap *overlap, void *data)
{
    Run *run = static_cast<Run *>(data);
    if ((overlap->first_region->reg_aircode &&
         !overlap->second_region->reg_aircode) ||
        (overlap->second_region->reg_aircode &&
         !overlap->first_region->reg_aircode))
        return;

    double depth = overlap->depth;
    point_t start, end;
    VMOVE(start, overlap->in_point);
    VMOVE(end, overlap->out_point);
    if (run->collect_box) {
        const bool active_pair =
            (overlap->first_region == run->active_candidate_first &&
             overlap->second_region == run->active_candidate_second) ||
            (overlap->first_region == run->active_candidate_second &&
             overlap->second_region == run->active_candidate_first);
        if (!active_pair) return;

        double box_near, box_far;
        if (!line_box_interval(overlap->origin, overlap->direction,
                run->box_min, run->box_max, box_near, box_far))
            return;
        vect_t from_origin;
        VSUB2(from_origin, overlap->in_point, overlap->origin);
        const double overlap_near = VDOT(from_origin, overlap->direction);
        VSUB2(from_origin, overlap->out_point, overlap->origin);
        const double overlap_far = VDOT(from_origin, overlap->direction);
        const double clipped_near = std::max(box_near, overlap_near);
        const double clipped_far = std::min(box_far, overlap_far);
        depth = clipped_far - clipped_near;
        if (depth <= run->opts.tolerance) return;
        VJOIN1(start, overlap->origin, clipped_near, overlap->direction);
        VJOIN1(end, overlap->origin, clipped_far, overlap->direction);
        run->candidate_overlap_events++;
    } else if (depth <= run->opts.tolerance) {
        return;
    }

    struct xray ray;
    VMOVE(ray.r_pt, overlap->origin);
    VMOVE(ray.r_dir, overlap->direction);
    record_issue(run, "overlap", overlap->first_region, overlap->second_region,
        depth, start, end, &ray, overlap->ray_id);
}

static bool
run_crofton_targeted_overlaps(Run &run, const std::vector<OverlapCandidate> &candidates)
{
    run.targeted_overlap = true;
    run.overlap_candidate_count = candidates.size();
    if (candidates.empty()) return true;
    const size_t candidate_count = candidates.size();
    const size_t rays_per_candidate = run.opts.rays / candidate_count;
    const size_t extra_ray_count = run.opts.rays % candidate_count;
    const bool random_sequence = rt_crofton_resolve_sequence(run.opts.sequence) ==
	RT_CROFTON_SEQUENCE_RANDOM;
    size_t ray_offset = 0;
    for (size_t candidate_index = 0; candidate_index < candidate_count; candidate_index++) {
        const auto &candidate = candidates[candidate_index];
        const size_t candidate_budget = rays_per_candidate +
            (candidate_index < extra_ray_count ? 1 : 0);
        CandidateResult candidate_result;
        candidate_result.first = candidate.first->reg_name;
        candidate_result.second = candidate.second->reg_name;
        candidate_result.first_bit = candidate.first->reg_bit;
        candidate_result.second_bit = candidate.second->reg_bit;
        candidate_result.allocated_rays = candidate_budget;
        if (!candidate_budget) {
            run.candidate_results.push_back(candidate_result);
            continue;
        }

        VMOVE(run.box_min, candidate.min);
        VMOVE(run.box_max, candidate.max);
        run.active_candidate_first = candidate.first;
        run.active_candidate_second = candidate.second;
        run.collect_box = true;
        run.box_chord = 0.0;
        run.box_crossings = 0;
        run.box_rays = 0;
        run.box_stability_reached = false;
        run.box_calibration_reached = false;
        run.box_stability_mm = 0.0;
        run.box_volume_error = 0.0;
        run.box_area_error = 0.0;
        run.candidate_overlap_events = 0;
        run.overlap_miss_probability = 0.0;
        run.box_exact_volume = (candidate.max[X] - candidate.min[X]) *
            (candidate.max[Y] - candidate.min[Y]) *
            (candidate.max[Z] - candidate.min[Z]);
        run.box_exact_area = 2.0 * ((candidate.max[X] - candidate.min[X]) *
            (candidate.max[Y] - candidate.min[Y]) +
            (candidate.max[X] - candidate.min[X]) * (candidate.max[Z] - candidate.min[Z]) +
            (candidate.max[Y] - candidate.min[Y]) * (candidate.max[Z] - candidate.min[Z]));
        run.box_direction_rays = {{0, 0, 0}};
        double previous_radius = -1.0;
        size_t candidate_fired = 0;
        const size_t invalid_before = run.invalid_partitions;
        do {
            const size_t batch = run.opts.stability > 0.0
                ? std::min(BOX_STABILITY_BATCH_RAYS, candidate_budget - candidate_fired)
                : candidate_budget;
            struct rt_crofton_stats stats;
            struct rt_crofton_params params = {
                batch, 0.0, 0.0, RT_CROFTON_STABILITY_DEFAULT, NULL, NULL,
                RT_CROFTON_DOMAIN_SPHERE};
            const int result = rt_crofton_visit_rays_seeded_ex(&stats,
                run.rtip, &params, ray_offset, candidate.min, candidate.max,
                run.opts.sequence, run.opts.seed, 0, visit_ray, visit_overlap,
                !run.opts.invalid_path.empty() ? visit_invalid : NULL, &run);
            if (result < 0) {
                run.collect_box = false;
                run.active_candidate_first = NULL;
                run.active_candidate_second = NULL;
                return false;
            }
            publish_plot(run, false, false);
            ray_offset += stats.ray_count;
            run.accepted_rays += stats.accepted_ray_count;
            run.invalid_partitions += stats.invalid_partition_count;
            run.rejected_rays += stats.invalid_ray_count;
            candidate_fired += stats.ray_count;
            if (run.opts.stability > 0.0 && run.box_rays && run.box_chord > 0.0) {
                const double dx = candidate.max[X] - candidate.min[X];
                const double dy = candidate.max[Y] - candidate.min[Y];
                const double dz = candidate.max[Z] - candidate.min[Z];
                const double radius = 0.5 * sqrt(dx * dx + dy * dy + dz * dz);
                const double estimate = M_PI * radius * radius *
                    run.box_chord / static_cast<double>(run.box_rays);
                const double area_estimate = 2.0 * M_PI * radius * radius *
                    static_cast<double>(run.box_crossings) /
                    static_cast<double>(run.box_rays);
                run.box_volume_error = run.box_exact_volume > 0.0
                    ? fabs(estimate - run.box_exact_volume) / run.box_exact_volume : 0.0;
                run.box_area_error = run.box_exact_area > 0.0
                    ? fabs(area_estimate - run.box_exact_area) / run.box_exact_area : 0.0;
                const double equivalent_radius = cbrt(estimate * 3.0 /
                    (4.0 * M_PI));
                const double calibration_tolerance = std::max(0.001,
                    run.opts.stability / std::max(radius, 1.0));
                const bool directional_coverage =
                    run.box_direction_rays[0] >= BOX_DIRECTION_MIN_RAYS &&
                    run.box_direction_rays[1] >= BOX_DIRECTION_MIN_RAYS &&
                    run.box_direction_rays[2] >= BOX_DIRECTION_MIN_RAYS;
                run.box_calibration_reached = run.box_volume_error <= calibration_tolerance &&
                    run.box_area_error <= 2.0 * calibration_tolerance && directional_coverage;
                if (previous_radius >= 0.0) {
                    const double change = fabs(equivalent_radius - previous_radius);
                    run.box_stability_mm = change;
                    if (change <= run.opts.stability && run.box_calibration_reached) {
                        run.box_stability_reached = true;
                        break;
                    }
                }
                previous_radius = equivalent_radius;
            }
        } while (candidate_fired < candidate_budget);
        if (random_sequence &&
            run.candidate_overlap_events == 0 && candidate_fired > 0) {
            /* Solve (1-p)^N = 1-confidence for the exact zero-event bound. */
            run.overlap_miss_probability = -expm1(
                log(1.0 - REPORT_CONFIDENCE) /
                static_cast<double>(candidate_fired));
        }
        candidate_result.fired_rays = candidate_fired;
        candidate_result.overlap_events = run.candidate_overlap_events;
        candidate_result.stability_mm = run.box_stability_mm;
        candidate_result.stability_evaluated =
            run.opts.stability > 0.0 && candidate_fired > BOX_STABILITY_BATCH_RAYS;
        candidate_result.stability_reached = run.box_stability_reached;
        candidate_result.calibration_reached = run.box_calibration_reached;
        candidate_result.volume_error = run.box_volume_error;
        candidate_result.area_error = run.box_area_error;
        candidate_result.direction_rays = run.box_direction_rays;
        candidate_result.event_probability_upper_bound =
            run.overlap_miss_probability;
        candidate_result.event_probability_bound_available =
            random_sequence &&
            run.candidate_overlap_events == 0 && candidate_fired > 0 &&
            run.invalid_partitions == invalid_before;
        run.candidate_results.push_back(candidate_result);
        run.collect_box = false;
        run.active_candidate_first = NULL;
        run.active_candidate_second = NULL;
    }
    run.ray_id = ray_offset;
    return true;
}

static void
report_crofton_progress(size_t ray_count, size_t UNUSED(crossing_count),
    double UNUSED(surface_area), double volume, double stability_mm,
    int stability_evaluated, double UNUSED(sampling_elapsed_ms), void *data)
{
    Run *run = static_cast<Run *>(data);
    publish_plot(*run, false, false);
    if (!run->report_progress)
        return;
    const int64_t now_us = bu_gettime();
    if (run->last_progress_us &&
        static_cast<double>(now_us - run->last_progress_us) / 1000.0 <
            PROGRESS_INTERVAL_MS)
        return;
    run->last_progress_us = now_us;
    const double total_elapsed_ms = elapsed_ms(run->analysis_start_us);
    const size_t total_rays = run->ray_id + ray_count;
    const double rays_per_second = total_elapsed_ms > 0.0 ?
        1000.0 * total_rays / total_elapsed_ms : 0.0;
    char message[512] = {0};
    if (stability_evaluated && run->opts.stability > 0.0) {
        snprintf(message, sizeof(message),
            "gqa progress: %.1f s, %zu rays, %.3g rays/s, "
            "current volume %.9g mm^3, stability %.6g / %.6g mm",
            total_elapsed_ms / 1000.0, total_rays, rays_per_second,
            volume, stability_mm, run->opts.stability);
    } else {
        snprintf(message, sizeof(message),
            "gqa progress: %.1f s, %zu rays, %.3g rays/s, "
            "current volume %.9g mm^3",
            total_elapsed_ms / 1000.0, total_rays, rays_per_second, volume);
    }
    run->report_progress(message, run->progress_data);
}

static int
crofton_measurement_stability(size_t accepted_ray_count, double *change_mm,
    void *data)
{
    Run *run = static_cast<Run *>(data);
    if (!run || !change_mm || !accepted_ray_count) return 0;

    Metric current;
    for (const auto &item : run->regions) {
	if (!run->opts.include_air && item.first->reg_aircode) continue;
	if (!item.second.hits) return 0;
	add_metric(current, item.second);
    }
    current.volume /= accepted_ray_count;
    current.mass /= accepted_ray_count;
    current.area /= accepted_ray_count;
    for (double &component : current.inertia)
	component /= accepted_ray_count;

    if (!run->have_previous_crofton_metric) {
	run->previous_crofton_metric = current;
	run->have_previous_crofton_metric = true;
	return 0;
    }
    const bool evaluated = measurement_stability(*change_mm, current,
	run->previous_crofton_metric, run->opts.measures);
    run->previous_crofton_metric = current;
    return evaluated ? 1 : 0;
}

static bool
run_crofton_single(Run &run, size_t ray_count, uint64_t stream_id,
    struct rt_crofton_session *session = NULL, double time_ms = -1.0)
{
    struct rt_crofton_stats stats;
    const double sampling_time_ms = time_ms >= 0.0 ?
        time_ms : run.opts.time_ms;
    unsigned int stability_metrics = RT_CROFTON_STABILITY_DEFAULT;
    if (run.opts.measures & AREA)
        stability_metrics |= RT_CROFTON_STABILITY_SURFACE_AREA;
    if (run.opts.measures & VOLUME)
        stability_metrics |= RT_CROFTON_STABILITY_VOLUME;
    struct rt_crofton_params params = {
        ray_count, run.opts.stability, sampling_time_ms,
        stability_metrics,
        (run.report_progress || plot_enabled(run)) ?
	    report_crofton_progress : NULL,
        (run.report_progress || plot_enabled(run)) ? &run : NULL,
        run.opts.line_domain,
        (run.opts.stability > 0.0 &&
            (run.opts.measures & (MASS | CENTROID | MOMENTS |
	    VOLUME_CENTROID))) ? crofton_measurement_stability : NULL,
        &run};
    const bool weighted = run.opts.line_domain == RT_CROFTON_DOMAIN_BOX;
    const fastf_t *line_min = weighted ? run.grid_min : NULL;
    const fastf_t *line_max = weighted ? run.grid_max : NULL;
    const size_t initial_ray_count = run.ray_id;
    const bool use_ray_diagnostics = run.opts.checks != 0;
    int visit_result;
    if (use_ray_diagnostics) {
        visit_result = rt_crofton_visit_rays_seeded_ex(&stats, run.rtip,
            &params, 0, line_min, line_max, run.opts.sequence, run.opts.seed,
            stream_id, visit_ray,
            (run.opts.checks & OVERLAPS) ? visit_overlap : NULL,
            !run.opts.invalid_path.empty() ? visit_invalid : NULL, &run);
    } else if (session) {
        visit_result = rt_crofton_session_visit_seeded(session, &stats,
            &params, 0, line_min, line_max, run.opts.sequence, run.opts.seed,
            stream_id, visit_segment, NULL, &run);
    } else {
        visit_result = rt_crofton_visit_seeded(&stats, run.rtip, &params,
            0, line_min, line_max, run.opts.sequence, run.opts.seed, stream_id,
            visit_segment, !run.opts.invalid_path.empty() ?
            visit_invalid : NULL, &run);
    }
    if (visit_result < 0) {
	bu_vls_printf(run.result,
	    "Crofton sampling failed.\n");
	return false;
    }
    publish_plot(run, true, false);
    if (!std::isfinite(stats.volume) || !std::isfinite(stats.surface_area)) {
	bu_vls_printf(run.result,
	    "Crofton time budget produced a non-finite estimate.\n");
	return false;
    }
    if (!stats.accepted_ray_count) {
	bu_vls_printf(run.result, "Crofton sampling produced no valid rays.\n");
	return false;
    }
    run.model_volume = run.opts.include_air ? stats.volume : 0.0;
    run.model_area = run.opts.include_air ? stats.surface_area : 0.0;
    run.ray_id = initial_ray_count + stats.ray_count;
    run.accepted_rays += stats.accepted_ray_count;
    run.observed_stability = stats.stability_mm;
    run.observed_stability_evaluated = stats.stability_evaluated != 0;
    run.crofton_stop_reason = stats.stop_reason;
    run.invalid_partitions += stats.invalid_partition_count;
    run.rejected_rays += stats.invalid_ray_count;
    /* Every callback carries the inverse line-offset density.  Sphere mode
     * supplies its constant disk area and box mode supplies A(d), so all
     * attributed integrals use the same division by accepted ray count. */
    const double volume_scale = 1.0 / stats.accepted_ray_count;
    const double area_scale = volume_scale;
    for (auto &item : run.regions) {
	Metric &metric = item.second;
	metric.volume *= volume_scale;
	metric.mass *= volume_scale;
	for (double &value : metric.inertia) value *= volume_scale;
	metric.area *= area_scale;
	if (!run.opts.include_air) {
	    run.model_volume += metric.volume;
	    run.model_area += metric.area;
	}
	run.model_mass += metric.mass;
    }
    return true;
}

static void
divide_metric(Metric &metric, double divisor)
{
    metric.volume /= divisor;
    metric.mass /= divisor;
    metric.area /= divisor;
    for (double &value : metric.inertia) value /= divisor;
    metric.hits = static_cast<size_t>(
        static_cast<double>(metric.hits) / divisor);
}

static Metric
model_metric(const Run &run)
{
    Metric total;
    for (const auto &item : run.regions) add_metric(total, item.second);
    total.volume = run.model_volume;
    total.mass = run.model_mass;
    total.area = run.model_area;
    return total;
}

static void
append_metric_values(SampleValues &values,
    const std::string &prefix, const Metric &metric, int measures,
    bool known_zero = false)
{
    if (measures & VOLUME)
        values.scalars[prefix + "volume_mm3"] = {metric.volume, metric.hits > 0 || known_zero};
    if (measures & MASS)
        values.scalars[prefix + "mass_g"] = {metric.mass, metric.hits > 0 || known_zero};
    if (measures & AREA)
        values.scalars[prefix + "area_mm2"] = {metric.area, metric.hits > 0 || known_zero};
    if (measures & VOLUME_CENTROID) {
        values.ratios[prefix + "volume_centroid_x_mm"] =
            {metric.volume * metric.volume_center[X], metric.volume,
	    metric.volume_origin[X]};
        values.ratios[prefix + "volume_centroid_y_mm"] =
            {metric.volume * metric.volume_center[Y], metric.volume,
	    metric.volume_origin[Y]};
        values.ratios[prefix + "volume_centroid_z_mm"] =
            {metric.volume * metric.volume_center[Z], metric.volume,
	    metric.volume_origin[Z]};
    }
    if (measures & CENTROID) {
        values.ratios[prefix + "centroid_x_mm"] =
            {metric.mass * metric.center[X], metric.mass, metric.origin[X]};
        values.ratios[prefix + "centroid_y_mm"] =
            {metric.mass * metric.center[Y], metric.mass, metric.origin[Y]};
        values.ratios[prefix + "centroid_z_mm"] =
            {metric.mass * metric.center[Z], metric.mass, metric.origin[Z]};
    }
    if (measures & MOMENTS)
        values.inertia[prefix] = metric;
}

static bool
assign_object(const Options &opts, const char *region_path,
    std::string &assigned)
{
    size_t matches = 0;
    const std::string path = region_path;
    for (const auto &object : opts.objects) {
        const std::string prefix = object.empty() || object[0] == '/' ?
            object : "/" + object;
        if (path.compare(0, prefix.size(), prefix) == 0 &&
            (path.size() == prefix.size() || path[prefix.size()] == '/')) {
            assigned = object;
            matches++;
        }
    }
    return matches == 1;
}

static SampleValues
sample_values(const Run &run)
{
    SampleValues values;
    const bool only_excluded_air = !run.opts.include_air &&
	std::all_of(run.regions.begin(), run.regions.end(),
	    [](const auto &item) { return item.first->reg_aircode != 0; });
    append_metric_values(values, "model.", model_metric(run),
        run.opts.measures, only_excluded_air);
    if (run.opts.accuracy_scope_all) {
        std::map<std::string, Metric> object_totals;
        std::set<std::string> contributing_objects;
        std::set<std::string> excluded_objects;
        bool object_membership_clear = true;
        for (const auto &object : run.opts.objects) object_totals[object];
        for (const auto &item : run.regions) {
            const bool excluded = !run.opts.include_air && item.first->reg_aircode;
            const std::string prefix = "region:" +
                std::string(item.first->reg_name) + "#" +
                std::to_string(item.first->reg_bit) + ".";
            if (!excluded)
                append_metric_values(values, prefix, item.second,
                    run.opts.measures);
            std::string assigned;
            if (assign_object(run.opts, item.first->reg_name, assigned)) {
                if (excluded)
                    excluded_objects.insert(assigned);
                else {
                    contributing_objects.insert(assigned);
                    add_metric(object_totals[assigned], item.second);
                }
            } else
                object_membership_clear = false;
        }
        if (object_membership_clear) {
            for (const auto &item : object_totals) {
                append_metric_values(values, "object:" + item.first + ".",
                    item.second, run.opts.measures,
                    excluded_objects.count(item.first) &&
                        !contributing_objects.count(item.first));
            }
        }
    }
    return values;
}

static double
absolute_tolerance(const Options &opts, const std::string &metric)
{
    static const std::map<std::string, std::string> suffix_to_target = {
        {".volume_mm3", "volume"},
        {".mass_g", "mass"},
        {".area_mm2", "area"},
        {".inertia_xx_g_mm2", "moments"},
        {".inertia_yy_g_mm2", "moments"},
        {".inertia_zz_g_mm2", "moments"},
        {".inertia_xy_g_mm2", "moments"},
        {".inertia_xz_g_mm2", "moments"},
        {".inertia_yz_g_mm2", "moments"}};
    for (const auto &entry : suffix_to_target) {
        if (metric.size() >= entry.first.size() &&
            metric.compare(metric.size() - entry.first.size(),
                entry.first.size(), entry.first) == 0) {
            auto target = opts.absolute_error.find(entry.second);
            return target == opts.absolute_error.end() ? 0.0 : target->second;
        }
    }
    return 0.0;
}

static void
set_interval_target(UncertaintyInterval &interval, const Options &opts)
{
    const double absolute = absolute_tolerance(opts, interval.metric);
    const double relative_tolerance = opts.relative_error > 0.0 ?
        opts.relative_error * fabs(interval.estimate) : 0.0;
    interval.target_tolerance = std::max(relative_tolerance,
        absolute);
    interval.target_applies = opts.relative_error > 0.0 || absolute > 0.0;
    interval.target_met = interval.available && interval.target_applies &&
        interval.half_width <= interval.target_tolerance;
}

static std::vector<UncertaintyInterval>
calculate_intervals(
    const std::vector<SampleValues> &replicates,
    const Options &opts)
{
    std::vector<UncertaintyInterval> intervals;
    if (replicates.size() != UNCERTAINTY_REPLICATES) return intervals;
    for (const auto &item : replicates.front().scalars) {
        UncertaintyInterval interval;
        interval.metric = item.first;
        std::vector<double> estimates;
        estimates.reserve(replicates.size());
        bool observed = false;
        for (const auto &replicate : replicates) {
            auto value = replicate.scalars.find(item.first);
            if (value == replicate.scalars.end() ||
                !std::isfinite(value->second.estimate)) {
                estimates.clear();
                break;
            }
            estimates.push_back(value->second.estimate);
            observed = observed || value->second.observed;
        }
        /* No observed partition cannot distinguish empty geometry from a
         * missed feature.  A zero empirical variance supplies no evidence
         * for a zero-width interval in that case.  Explicitly excluded air
         * is a known zero contribution and does not need ray evidence.
         * Keep the general-purpose
         * interval API usable for genuinely constant, observed integrands. */
        if (observed && estimates.size() == replicates.size()) {
            struct analyze_sampling_interval result;
            interval.available = analyze_sampling_interval95(&result,
                estimates.data(), estimates.size()) == ANALYZE_OK;
            if (interval.available) {
                interval.estimate = result.estimate;
                interval.half_width = result.half_width;
            }
        }
        set_interval_target(interval, opts);
        intervals.push_back(interval);
    }
    for (const auto &item : replicates.front().ratios) {
        UncertaintyInterval interval;
        interval.metric = item.first;
        double reference_offset = item.second.offset;
        for (const auto &replicate : replicates) {
            auto value = replicate.ratios.find(item.first);
            if (value != replicate.ratios.end() && value->second.denominator > 0.0) {
                reference_offset = value->second.offset;
                break;
            }
        }
        std::vector<double> numerators;
        std::vector<double> denominators;
        numerators.reserve(replicates.size());
        denominators.reserve(replicates.size());
        for (const auto &replicate : replicates) {
            auto value = replicate.ratios.find(item.first);
            if (value == replicate.ratios.end()) {
                numerators.clear();
                denominators.clear();
                break;
            }
            numerators.push_back(value->second.numerator +
                (value->second.offset - reference_offset) * value->second.denominator);
            denominators.push_back(value->second.denominator);
        }
        if (numerators.size() == replicates.size()) {
            struct analyze_sampling_interval result;
            interval.available = analyze_sampling_ratio_interval95(&result,
                numerators.data(), denominators.data(), numerators.size()) ==
                ANALYZE_OK;
            if (interval.available) {
                interval.estimate = result.estimate + reference_offset;
                interval.half_width = result.half_width;
            }
        }
        set_interval_target(interval, opts);
        intervals.push_back(interval);
    }
    for (const auto &item : replicates.front().inertia) {
        static const std::array<const char *, 6> names = {{
            "inertia_xx_g_mm2", "inertia_yy_g_mm2", "inertia_zz_g_mm2",
            "inertia_xy_g_mm2", "inertia_xz_g_mm2", "inertia_yz_g_mm2"}};
        Metric total;
        std::vector<const Metric *> metrics;
        for (const auto &replicate : replicates) {
            auto value = replicate.inertia.find(item.first);
            if (value == replicate.inertia.end()) {
                metrics.clear();
                break;
            }
            add_metric(total, value->second);
            metrics.push_back(&value->second);
        }

        /* Fix the reference at the pooled centroid.  These replicate
         * tensors retain the paired mass/centroid/inertia covariance
         * and linearize centroidal inertia about the reported estimate. */
        std::vector<std::array<double, 6>> tensors;
        std::vector<double> masses;
        for (const Metric *metric : metrics) {
            tensors.push_back(inertia_about(*metric, total));
            masses.push_back(metric->mass);
        }
        struct analyze_sampling_interval mass_interval;
        const bool reliable_center = masses.size() == replicates.size() &&
            analyze_sampling_interval95(&mass_interval, masses.data(), masses.size()) ==
                ANALYZE_OK && mass_interval.estimate > mass_interval.half_width;
        for (size_t component = 0; component < names.size(); component++) {
            UncertaintyInterval interval;
            interval.metric = item.first + names[component];
            std::vector<double> estimates;
            for (const auto &tensor : tensors)
                estimates.push_back(tensor[component]);
            if (reliable_center && estimates.size() == replicates.size()) {
                struct analyze_sampling_interval result;
                interval.available = analyze_sampling_interval95(&result,
                    estimates.data(), estimates.size()) == ANALYZE_OK;
                if (interval.available) {
                    interval.estimate = result.estimate;
                    interval.half_width = result.half_width;
                }
            }
            set_interval_target(interval, opts);
            intervals.push_back(interval);
        }
    }
    return intervals;
}

static std::vector<CentroidUncertainty>
calculate_centroid_regions(const std::vector<SampleValues> &replicates,
    const Options &opts)
{
    static const std::array<std::string, 3> suffixes = {{
	"centroid_x_mm", "centroid_y_mm", "centroid_z_mm"}};
    std::vector<CentroidUncertainty> regions;
    if (replicates.size() != UNCERTAINTY_REPLICATES) return regions;

    for (const auto &item : replicates.front().ratios) {
	if (item.first.size() < suffixes[X].size() ||
	    item.first.compare(item.first.size() - suffixes[X].size(),
		suffixes[X].size(), suffixes[X]) != 0)
	    continue;

	const std::string prefix = item.first.substr(0,
	    item.first.size() - suffixes[X].size());
	CentroidUncertainty uncertainty;
	uncertainty.metric = prefix + "centroid_mm";
	std::array<double, 3> reference_offsets = {{0.0, 0.0, 0.0}};
	for (size_t component = 0; component < suffixes.size(); component++) {
	    const std::string name = prefix + suffixes[component];
	    for (const auto &replicate : replicates) {
		auto value = replicate.ratios.find(name);
		if (value != replicate.ratios.end() &&
		    value->second.denominator > 0.0) {
		    reference_offsets[component] = value->second.offset;
		    break;
		}
	    }
	}

	std::vector<double> numerators;
	std::vector<double> denominators;
	numerators.reserve(3 * replicates.size());
	denominators.reserve(replicates.size());
	bool complete = true;
	for (const auto &replicate : replicates) {
	    double denominator = 0.0;
	    for (size_t component = 0; component < suffixes.size(); component++) {
		const std::string name = prefix + suffixes[component];
		auto value = replicate.ratios.find(name);
		if (value == replicate.ratios.end() ||
		    (component && !EQUAL(value->second.denominator, denominator))) {
		    complete = false;
		    break;
		}
		denominator = value->second.denominator;
		numerators.push_back(value->second.numerator +
		    (value->second.offset - reference_offsets[component]) *
		    denominator);
	    }
	    if (!complete) break;
	    denominators.push_back(denominator);
	}

	struct analyze_sampling_vector_region result;
	uncertainty.available = complete &&
	    denominators.size() == replicates.size() &&
	    analyze_sampling_ratio_vector_region95(&result,
		numerators.data(), denominators.data(), denominators.size()) ==
		ANALYZE_OK;
	if (uncertainty.available) {
	    for (size_t component = 0; component < suffixes.size(); component++)
		uncertainty.estimate[component] = result.estimate[component] +
		    reference_offsets[component];
	    uncertainty.radius = result.radius;
	}
	const std::string volume_prefix = "volume_";
	const bool volume_centroid = prefix.size() >= volume_prefix.size() &&
	    prefix.compare(prefix.size() - volume_prefix.size(),
		volume_prefix.size(), volume_prefix) == 0;
	auto target = opts.absolute_error.find(volume_centroid ?
	    "volume-centroid" : "centroid");
	uncertainty.target_applies = target != opts.absolute_error.end();
	if (uncertainty.target_applies)
	    uncertainty.target_tolerance = target->second;
	uncertainty.target_met = uncertainty.available &&
	    uncertainty.target_applies &&
	    uncertainty.radius <= uncertainty.target_tolerance;
	regions.push_back(uncertainty);
    }
    return regions;
}

class CroftonSessionGuard
{
    public:
        explicit CroftonSessionGuard(struct rt_i *rtip) :
            session(rt_crofton_session_create(rtip))
        {
        }

        ~CroftonSessionGuard()
        {
            rt_crofton_session_destroy(session);
        }

        CroftonSessionGuard(const CroftonSessionGuard &) = delete;
        CroftonSessionGuard &operator=(const CroftonSessionGuard &) = delete;

        struct rt_crofton_session *get() const
        {
            return session;
        }

    private:
        struct rt_crofton_session *session;
};

static bool
run_crofton_replicates(Run &run, size_t rays_per_replicate,
    uint64_t first_stream, struct rt_crofton_session *session,
    std::vector<SampleValues> &values,
    Metric &model_sum,
    std::map<const struct region *, Metric> &region_sums)
{
    for (size_t replicate = 0; replicate < UNCERTAINTY_REPLICATES;
         replicate++) {
        reset_measurements(run);
        if (!run_crofton_single(run, rays_per_replicate,
                first_stream + replicate, session, 0.0))
            return false;
        const Metric total = model_metric(run);
        add_metric(model_sum, total);
        for (const auto &item : run.regions)
            add_metric(region_sums[item.first], item.second);
        values.push_back(sample_values(run));
    }
    return true;
}

static bool
run_crofton_uncertainty(Run &run)
{
    CroftonSessionGuard session(run.rtip);
    if (!session.get()) {
        bu_vls_printf(run.result,
            "Cannot create Crofton worker session.\n");
        return false;
    }

    const bool accuracy_requested = run.opts.relative_error > 0.0 ||
        !run.opts.absolute_error.empty();
    const bool deadline_without_ray_limit = accuracy_requested &&
        run.opts.time_ms > 0.0 && !run.opts.rays_set;
    const size_t total_budget = deadline_without_ray_limit ?
        SIZE_MAX : run.opts.rays;
    size_t pilot_per_replicate = 0;
    size_t production_per_replicate =
        total_budget / UNCERTAINTY_REPLICATES;
    uint64_t production_stream = 0;

    if (accuracy_requested) {
        const size_t pilot_budget = deadline_without_ray_limit ?
            ADAPTIVE_PILOT_RAYS :
            std::min(ADAPTIVE_PILOT_RAYS, total_budget / 4);
        pilot_per_replicate = std::max(static_cast<size_t>(1),
            pilot_budget / UNCERTAINTY_REPLICATES);
        std::vector<SampleValues> pilot_values;
        Metric ignored_model;
        std::map<const struct region *, Metric> ignored_regions;
        const int64_t pilot_start_us = bu_gettime();
        if (!run_crofton_replicates(run, pilot_per_replicate, 0,
                session.get(), pilot_values, ignored_model, ignored_regions))
            return false;
        run.pilot_time_ms = elapsed_ms(pilot_start_us);
        run.pilot_rays =
            pilot_per_replicate * UNCERTAINTY_REPLICATES;
        if (run.pilot_time_ms > 0.0)
            run.pilot_throughput_rays_per_second =
                1000.0 * run.pilot_rays / run.pilot_time_ms;
        const std::vector<UncertaintyInterval> pilot_intervals =
            calculate_intervals(pilot_values, run.opts);
        const std::vector<CentroidUncertainty> pilot_centroid_regions =
            calculate_centroid_regions(pilot_values, run.opts);
        double required_scale = 1.0;
        const auto update_required_scale = [&required_scale](bool available,
            bool target_met, double extent, double tolerance) {
            if (!available || (!target_met && tolerance <= 0.0)) {
                required_scale = std::numeric_limits<double>::infinity();
                return;
            }
            /* An observed constant zero meets a relative-only zero target.
             * Avoid dividing by that tolerance after it has been met. */
            if (target_met) return;
            const double ratio = extent / tolerance;
            /*
             * The squared ratio is a root-n planning heuristic, not a
             * convergence claim, and the safety factor is an empirical
             * engineering margin.  QMC error need not follow a stable power
             * law.  Only the fresh independent production streams below
             * determine the reported status.  That separation follows
             * A. B. Owen's replication-based error-estimation guidance:
             * "Error estimation for quasi-Monte Carlo" (2025),
             * https://arxiv.org/abs/2501.00150v3, section 5.
             */
            required_scale = std::max(required_scale, ratio * ratio);
        };
        for (const auto &interval : pilot_intervals) {
            if (!interval.target_applies) continue;
            update_required_scale(interval.available, interval.target_met,
                interval.half_width, interval.target_tolerance);
        }
        for (const auto &region : pilot_centroid_regions) {
            if (!region.target_applies) continue;
            update_required_scale(region.available, region.target_met,
                region.radius, region.target_tolerance);
        }
        const size_t maximum_per_replicate =
            SIZE_MAX / UNCERTAINTY_REPLICATES;
        const double required = ceil(pilot_per_replicate * required_scale *
            ADAPTIVE_PLANNING_SAFETY_FACTOR);
        const size_t forecast_per_replicate =
            !std::isfinite(required) ||
            required >= static_cast<double>(maximum_per_replicate) ?
            maximum_per_replicate : static_cast<size_t>(required);
        production_per_replicate = forecast_per_replicate;
        run.forecast_production_rays = forecast_per_replicate *
            UNCERTAINTY_REPLICATES;

        if (!deadline_without_ray_limit) {
            const size_t remaining_budget = total_budget - run.pilot_rays;
            const size_t available_per_replicate =
                remaining_budget / UNCERTAINTY_REPLICATES;
            if (production_per_replicate > available_per_replicate) {
                production_per_replicate = available_per_replicate;
                run.ray_limit_limited = true;
            }
        }
        if (run.deadline_us) {
            const double deadline_capacity =
                run.pilot_throughput_rays_per_second *
                remaining_deadline_ms(run) *
                ADAPTIVE_DEADLINE_UTILIZATION /
                (1000.0 * UNCERTAINTY_REPLICATES);
            const size_t deadline_per_replicate =
                !std::isfinite(deadline_capacity) ||
                deadline_capacity >=
                    static_cast<double>(maximum_per_replicate) ?
                maximum_per_replicate :
                static_cast<size_t>(std::max(0.0,
                    floor(deadline_capacity)));
            if (production_per_replicate > deadline_per_replicate) {
                production_per_replicate = deadline_per_replicate;
                run.deadline_limited = true;
            }
        }
        production_stream = UNCERTAINTY_REPLICATES;
    }
    run.planned_production_rays = production_per_replicate *
        UNCERTAINTY_REPLICATES;

    if (!production_per_replicate) {
        bu_vls_printf(run.result,
            "Time or ray budget is too small for uncertainty production samples.\n");
        return false;
    }

    std::vector<SampleValues> production_values;
    Metric model_sum;
    std::map<const struct region *, Metric> region_sums;
    const int64_t production_start_us = bu_gettime();
    if (!run_crofton_replicates(run, production_per_replicate,
            production_stream, session.get(), production_values, model_sum,
            region_sums))
        return false;
    run.production_time_ms = elapsed_ms(production_start_us);
    run.production_rays =
        production_per_replicate * UNCERTAINTY_REPLICATES;
    if (!deadline_without_ray_limit)
        run.unused_rays = total_budget - run.pilot_rays -
            run.production_rays;
    run.deadline_hit = run.deadline_us &&
        remaining_deadline_ms(run) <= 0.0;
    run.uncertainty =
        calculate_intervals(production_values, run.opts);
    run.centroid_uncertainty =
        calculate_centroid_regions(production_values, run.opts);

    reset_measurements(run);
    divide_metric(model_sum, static_cast<double>(UNCERTAINTY_REPLICATES));
    run.model_volume = model_sum.volume;
    run.model_mass = model_sum.mass;
    run.model_area = model_sum.area;
    for (auto &item : run.regions) {
        Metric mean = region_sums[item.first];
        divide_metric(mean, static_cast<double>(UNCERTAINTY_REPLICATES));
        item.second = mean;
    }

    if (accuracy_requested) {
        bool available = !run.uncertainty.empty();
        bool target_met = available;
        bool target_applies = false;
        for (const auto &interval : run.uncertainty) {
            if (!interval.target_applies) continue;
            available = available && interval.available;
            target_applies = true;
            target_met = target_met && interval.target_met;
        }
        for (const auto &region : run.centroid_uncertainty) {
            if (!region.target_applies) continue;
            available = available && region.available;
            target_applies = true;
            target_met = target_met && region.target_met;
        }
        if (run.rejected_rays || !available || !target_applies)
            run.accuracy_status = "insufficient_evidence";
        else if (target_met)
            run.accuracy_status = "target_met";
        else if (run.deadline_hit || run.deadline_limited)
            run.accuracy_status = "time_limit";
        else
            run.accuracy_status = "target_not_met";
    } else {
        run.accuracy_status = "not_requested";
    }
    return true;
}

static bool
run_crofton(Run &run)
{
    if (run.opts.checks == OVERLAPS && run.opts.measures == 0 &&
        ZERO(run.opts.time_ms)) {
        const std::vector<OverlapCandidate> candidates =
            find_overlap_candidates(run.rtip, run.opts.tolerance);
        return run_crofton_targeted_overlaps(run, candidates);
    }
    if (run.opts.uncertainty)
        return run_crofton_uncertainty(run);
    const bool ray_count_is_limit = run.opts.rays_set ||
        (run.opts.time_ms <= 0.0 && run.opts.stability <= 0.0);
    double sampling_time_ms = -1.0;
    if (run.deadline_us) {
        sampling_time_ms = remaining_deadline_ms(run);
        if (sampling_time_ms <= 0.0) {
            bu_vls_printf(run.result,
                "Crofton deadline expired during setup.\n");
            return false;
        }
    }
    return run_crofton_single(run,
        ray_count_is_limit ? run.opts.rays : 0, 0, NULL, sampling_time_ms);
}

static bool
has_active_matrix(struct db_i *dbip, const std::string &name)
{
    struct db_full_path path = DB_FULL_PATH_INIT_ZERO;
    if (db_string_to_path(&path, dbip, name.c_str()) != 0) {
	db_free_full_path(&path);
	return true;
    }
    mat_t previous, current;
    MAT_IDN(previous);
    bool active = false;
    for (size_t depth = 1; depth < path.fp_len; depth++) {
	/* A singular prefix can hide a later arc transform in the product. */
	if (ZERO(bn_mat_determinant(previous))) { active = true; break; }
	if (!db_path_to_mat(dbip, &path, current, static_cast<int>(depth))) { active = true; break; }
	for (int k = 0; k < 16; k++) {
	    if (!EQUAL(current[k], previous[k])) { active = true; break; }
	}
	if (active) break;
	MAT_COPY(previous, current);
    }
    db_free_full_path(&path);
    return active;
}

static std::string
summary_path(struct db_i *dbip, const std::string &full,
	     const std::set<std::string> &all_paths)
{
    if (has_active_matrix(dbip, full)) return full;
    size_t at = full.rfind('/');
    while (at != std::string::npos) {
	const std::string suffix = full.substr(at+1);
	size_t matches = 0;
	for (const auto &other : all_paths) {
	    if (other.size() >= suffix.size() &&
		other.compare(other.size()-suffix.size(), suffix.size(), suffix) == 0 &&
		(other.size() == suffix.size() ||
		 other[other.size()-suffix.size()-1] == '/'))
		matches++;
	}
	if (matches == 1) return suffix;
	if (at == 0) break;
	at = full.rfind('/', at-1);
    }
    return full;
}

static std::array<double, 3>
merge_center(double to_weight, std::array<double, 3> &to_origin,
    std::array<double, 3> &to_center, double from_weight,
    const std::array<double, 3> &from_origin,
    const std::array<double, 3> &from_center)
{
    std::array<double, 3> offset = {{0.0, 0.0, 0.0}};
    if (from_weight <= 0.0) return offset;
    if (to_weight <= 0.0) {
	to_origin = from_origin;
	to_center = from_center;
	return offset;
    }

    const double fraction = from_weight / (to_weight + from_weight);
    for (size_t axis = 0; axis < offset.size(); axis++) {
	offset[axis] = (from_origin[axis] - to_origin[axis]) +
	    (from_center[axis] - to_center[axis]);
	to_center[axis] += fraction * offset[axis];
    }
    return offset;
}

static void
add_metric(Metric &to, const Metric &from)
{
    /* Local centers avoid subtracting large origin-referenced moments.  The
     * reduced-mass shift adds only the separation contribution when merging
     * centroidal tensors. */
    (void)merge_center(to.volume, to.volume_origin, to.volume_center,
	from.volume, from.volume_origin, from.volume_center);
    if (from.mass > 0.0) {
	if (to.mass > 0.0) {
	    const double fraction = from.mass / (to.mass + from.mass);
	    const std::array<double, 3> offset = merge_center(to.mass,
		to.origin, to.center, from.mass, from.origin, from.center);
	    add_parallel_axis(to.inertia, to.mass * fraction, offset);
	    for (size_t component = 0; component < to.inertia.size(); component++)
		to.inertia[component] += from.inertia[component];
	} else {
	    (void)merge_center(to.mass, to.origin, to.center,
		from.mass, from.origin, from.center);
	    to.inertia = from.inertia;
	}
    }
    to.volume += from.volume;
    to.mass += from.mass;
    to.area += from.area;
    to.hits += from.hits;
}

static std::array<double, 3>
radii_of_gyration(const Metric &metric)
{
    const double mass_root = std::sqrt(metric.mass);
    return {{std::sqrt(metric.inertia[X]) / mass_root,
	std::sqrt(metric.inertia[Y]) / mass_root,
	std::sqrt(metric.inertia[Z]) / mass_root}};
}

static nlohmann::json
metric_json(const Metric &m, int measures)
{
    nlohmann::json j;
    if (measures & VOLUME) j["volume_mm3"] = m.volume;
    if (measures & MASS) j["mass_g"] = m.mass;
    if (measures & AREA) j["area_mm2"] = m.area;
    if ((measures & VOLUME_CENTROID) && m.volume > 0.0)
	j["volume_centroid_mm"] = {
	    m.volume_origin[X] + m.volume_center[X],
	    m.volume_origin[Y] + m.volume_center[Y],
	    m.volume_origin[Z] + m.volume_center[Z]};
    if ((measures & CENTROID) && m.mass > 0.0)
	j["centroid_mm"] = {m.origin[X] + m.center[X],
	    m.origin[Y] + m.center[Y], m.origin[Z] + m.center[Z]};
    if (measures & MOMENTS) {
	if (m.mass > 0.0) {
	    const auto &inertia = m.inertia;
	    j["inertia_tensor_g_mm2"] = {
		{inertia[0], inertia[3], inertia[4]},
		{inertia[3], inertia[1], inertia[5]},
		{inertia[4], inertia[5], inertia[2]}};
	    j["radii_of_gyration_mm"] = radii_of_gyration(m);
	} else {
	    j["inertia_tensor_g_mm2"] = nullptr;
	    j["radii_of_gyration_mm"] = nullptr;
	}
    }
    j["observed_segments"] = m.hits;
    return j;
}

static bool
finite_metric(const Metric &metric, int measures)
{
    if ((measures & (VOLUME | VOLUME_CENTROID)) &&
	!std::isfinite(metric.volume)) return false;
    if ((measures & MASS) && !std::isfinite(metric.mass)) return false;
    if (metric.volume > 0.0 && (measures & VOLUME_CENTROID)) {
	for (size_t axis = 0; axis < metric.volume_center.size(); axis++)
	    if (!std::isfinite(metric.volume_origin[axis] +
	    metric.volume_center[axis])) return false;
    }
    if (metric.mass > 0.0) {
	if (measures & CENTROID) {
	    for (size_t axis = 0; axis < metric.center.size(); axis++)
		if (!std::isfinite(metric.origin[axis] + metric.center[axis]))
		    return false;
	}
	if (measures & MOMENTS) {
	    for (double component : metric.inertia)
		if (!std::isfinite(component)) return false;
	}
    }
    return !(measures & AREA) || std::isfinite(metric.area);
}

static bool
write_json_file(struct bu_vls *out, const std::string &path,
                const nlohmann::json &contents, const char *description)
{
    const std::string temporary = temporary_output_path(path);
    std::ofstream stream(temporary.c_str(), std::ios::out | std::ios::trunc);
    if (!stream) {
        bu_vls_printf(out, "Cannot open temporary %s output for %s\n",
            description, path.c_str());
        return false;
    }
    stream << contents.dump(2) << '\n';
    stream.flush();
    const bool write_ok = stream.good();
    stream.close();
    if (!write_ok || !stream.good()) {
        bu_vls_printf(out, "Cannot write %s output %s\n",
            description, path.c_str());
        bu_file_delete(temporary.c_str());
        return false;
    }
    return publish_output(out, temporary, path, description);
}

static const char *
crofton_stop_reason_name(enum rt_crofton_stop_reason reason)
{
    switch (reason) {
        case RT_CROFTON_STOP_RAYS:
            return "ray_limit";
        case RT_CROFTON_STOP_STABILITY:
            return "stable";
        case RT_CROFTON_STOP_TIME:
            return "time_limit";
        default:
            return "none";
    }
}

static const char *
grid_stop_reason_name(GridStopReason reason)
{
    switch (reason) {
	case GRID_STOP_REFINEMENT_LIMIT:
	    return "refinement_limit";
	case GRID_STOP_STABILITY:
	    return "stable";
	case GRID_STOP_TIME:
	    return "time_limit";
	case GRID_STOP_MAX_LEVELS:
	    return "maximum_refinement_levels";
	default:
	    return "none";
    }
}

static const char *
sampler_name(Sampler sampler)
{
    switch (sampler) {
	case GRID_ROTATED:
	    return "grid-rotated";
	case CROFTON:
	    return "crofton";
	default:
	    return "grid";
    }
}

static bool
report(Run &run)
{
    struct bu_vls *out = run.result;
    if (run.analysis_start_us)
        run.elapsed_time_ms = elapsed_ms(run.analysis_start_us);
    if (run.deadline_us) {
        run.deadline_hit = remaining_deadline_ms(run) <= 0.0;
        if (run.deadline_hit && run.accuracy_status == "target_not_met")
            run.accuracy_status = "time_limit";
    }
    const bool crofton = run.opts.sampler == CROFTON;
    const enum rt_crofton_sequence resolved_sequence = crofton ?
        rt_crofton_resolve_sequence(run.opts.sequence) :
        RT_CROFTON_SEQUENCE_DEFAULT;
    const char *sequence_name =
        resolved_sequence == RT_CROFTON_SEQUENCE_QMC ? "qmc" :
        (resolved_sequence == RT_CROFTON_SEQUENCE_RANDOM ? "random" : "none");
    Metric total;
    for (const auto &item : run.regions) add_metric(total, item.second);
    total.volume = run.model_volume;
    total.mass = run.model_mass;
    total.area = run.model_area;
    std::map<std::string, Metric> object_totals;
    bool object_membership_clear = true;
    if (!run.opts.json_path.empty()) {
	for (const auto &object : run.opts.objects) object_totals[object];
	for (const auto &item : run.regions) {
	    std::string assigned;
	    if (assign_object(run.opts, item.first->reg_name, assigned))
		add_metric(object_totals[assigned], item.second);
	    else object_membership_clear = false;
	}
    }
    bool finite = finite_metric(total, run.opts.measures);
    for (const auto &item : run.regions)
	finite = finite && finite_metric(item.second, run.opts.measures);
    if (object_membership_clear) {
	for (const auto &item : object_totals)
	    finite = finite && finite_metric(item.second, run.opts.measures);
    }
    if (!finite) {
	bu_vls_printf(out, "Analysis measurements exceed the finite numerical range.\n");
	return false;
    }
    bu_vls_printf(out, "gqa analysis (%s%s), %zu rays\n",
	sampler_name(run.opts.sampler),
	crofton ? (resolved_sequence == RT_CROFTON_SEQUENCE_QMC ?
	    ", qmc" : ", random") : "",
	run.ray_id);
    if (crofton && run.accepted_rays != run.ray_id)
	bu_vls_printf(out, "Accepted rays: %zu\n", run.accepted_rays);
    if (run.opts.measures & VOLUME) bu_vls_printf(out, "Volume: %.9g mm^3\n", run.model_volume);
    if (run.opts.measures & MASS) bu_vls_printf(out, "Mass: %.9g g\n", run.model_mass);
    if (run.opts.measures & AREA) bu_vls_printf(out, "Area: %.9g mm^2\n", run.model_area);
    if (run.opts.measures & VOLUME_CENTROID) {
	if (total.volume > 0.0)
	    bu_vls_printf(out, "Volume centroid: %.9g %.9g %.9g mm\n",
		total.volume_origin[X] + total.volume_center[X],
		total.volume_origin[Y] + total.volume_center[Y],
		total.volume_origin[Z] + total.volume_center[Z]);
	else
	    bu_vls_printf(out, "Volume centroid: undefined (zero volume)\n");
    }
    if (run.opts.measures & BOUNDS) {
	const double dx = run.grid_max[X] - run.grid_min[X];
	const double dy = run.grid_max[Y] - run.grid_min[Y];
	const double dz = run.grid_max[Z] - run.grid_min[Z];
	bu_vls_printf(out,
	    "Bounding box: %.9g %.9g %.9g  %.9g %.9g %.9g mm\n",
	    V3ARGS(run.grid_min), V3ARGS(run.grid_max));
	bu_vls_printf(out, "Bounding-box face areas: %.9g %.9g %.9g mm^2\n",
	    dy * dz, dz * dx, dx * dy);
    }
    if (run.opts.measures & CENTROID) {
	if (total.mass > 0.0)
	    bu_vls_printf(out, "Centroid: %.9g %.9g %.9g mm\n",
		total.origin[X] + total.center[X],
		total.origin[Y] + total.center[Y], total.origin[Z] + total.center[Z]);
	else
	    bu_vls_printf(out, "Centroid: undefined (zero mass)\n");
    }
    if (run.opts.measures & MOMENTS) {
	if (total.mass > 0.0) {
	    const auto &inertia = total.inertia;
	    bu_vls_printf(out, "Inertia tensor about centroid (g mm^2): [%.9g %.9g %.9g; %.9g %.9g %.9g; %.9g %.9g %.9g]\n",
		inertia[0], inertia[3], inertia[4],
		inertia[3], inertia[1], inertia[5],
		inertia[4], inertia[5], inertia[2]);
	    const auto radii = radii_of_gyration(total);
	    bu_vls_printf(out, "Radii of gyration about centroid (X Y Z, mm): %.9g %.9g %.9g\n",
		V3ARGS(radii));
	} else {
	    bu_vls_printf(out, "Inertia tensor about centroid: undefined (zero mass)\n");
	    bu_vls_printf(out, "Radii of gyration about centroid: undefined (zero mass)\n");
	}
    }
    if (run.opts.uncertainty) {
        bu_vls_printf(out,
            "Approximate 95%% sampling intervals (%zu independent replicates):\n",
            UNCERTAINTY_REPLICATES);
        for (const auto &interval : run.uncertainty) {
            if (interval.metric.compare(0, 6, "model.") != 0) continue;
            if (interval.available)
                bu_vls_printf(out, "  %s: %.9g +/- %.9g\n",
                    interval.metric.c_str() + 6, interval.estimate,
                    interval.half_width);
            else
                bu_vls_printf(out, "  %s: unavailable\n",
                    interval.metric.c_str() + 6);
        }
        for (const auto &region : run.centroid_uncertainty) {
            const bool mass_centroid = region.metric == "model.centroid_mm";
            const bool volume_centroid =
		region.metric == "model.volume_centroid_mm";
            if (!mass_centroid && !volume_centroid) continue;
            const char *label = volume_centroid ?
		"volume centroid" : "centroid";
            if (region.available)
                bu_vls_printf(out,
                    "  %s joint region: %.9g %.9g %.9g +/- %.9g mm (Euclidean)\n",
		    label,
                    region.estimate[X], region.estimate[Y], region.estimate[Z],
                    region.radius);
            else
                bu_vls_printf(out, "  %s joint region: unavailable\n", label);
        }
        if (run.opts.relative_error > 0.0 ||
            !run.opts.absolute_error.empty())
            bu_vls_printf(out, "Accuracy target: %s\n",
                run.accuracy_status.c_str());
        if (run.pilot_rays) {
            bu_vls_printf(out,
                "Adaptive plan: %zu pilot rays in %.3g ms, %zu forecast rays, "
                "%zu production rays in %.3g ms (safety factor %.3g)\n",
                run.pilot_rays, run.pilot_time_ms,
                run.forecast_production_rays, run.production_rays,
                run.production_time_ms, ADAPTIVE_PLANNING_SAFETY_FACTOR);
        }
        if (run.deadline_us) {
            bu_vls_printf(out,
                "Deadline: %.3g ms, elapsed %.3g ms%s%s\n",
                run.opts.time_ms, run.elapsed_time_ms,
                run.deadline_limited ? ", production limited" : "",
                run.deadline_hit ? ", reached" : "");
        }
    }
    if (run.grid_passes.size() > 1) {
        const GridPass &previous =
            run.grid_passes[run.grid_passes.size() - 2];
        const GridPass &current = run.grid_passes.back();
        if (run.opts.measures & VOLUME)
            bu_vls_printf(out, "Final refinement volume change: %.9g mm^3\n",
                fabs(current.volume - previous.volume));
        if (run.opts.measures & MASS)
            bu_vls_printf(out, "Final refinement mass change: %.9g g\n",
                fabs(current.mass - previous.mass));
        if (run.opts.measures & AREA)
            bu_vls_printf(out, "Final refinement area change: %.9g mm^2\n",
                fabs(current.area - previous.area));
    }
    bu_vls_printf(out, "Regions: %zu\n", run.regions.size());
    if (crofton) {
        if (run.targeted_overlap) {
            bu_vls_printf(out, "Overlap candidate boxes: %zu\n", run.overlap_candidate_count);
            size_t sampled_candidates = 0;
            for (const auto &candidate : run.candidate_results)
                if (candidate.fired_rays) sampled_candidates++;
            bu_vls_printf(out, "Overlap candidate boxes sampled: %zu\n",
                sampled_candidates);
        }
	if (run.observed_stability_evaluated)
	    bu_vls_printf(out, "Observed stability: %.9g mm\n",
		run.observed_stability);
	else if (run.opts.stability > 0.0)
	    bu_vls_printf(out, "Observed stability: unavailable\n");
	if (!run.opts.uncertainty && run.opts.stability > 0.0)
	    bu_vls_printf(out, "Stability target: %.9g mm%s\n",
		run.opts.stability,
		run.opts.stability_defaulted ? " (automatic)" : "");
	if (!run.opts.uncertainty &&
	    run.crofton_stop_reason != RT_CROFTON_STOP_NONE)
	    bu_vls_printf(out, "Stopping condition: %s\n",
		crofton_stop_reason_name(run.crofton_stop_reason));
	if (!run.opts.uncertainty && run.deadline_us)
	    bu_vls_printf(out, "Deadline: %.3g ms, elapsed %.3g ms%s\n",
		run.opts.time_ms, run.elapsed_time_ms,
		run.deadline_hit ? ", reached" : "");
	if (run.invalid_partitions)
	    bu_vls_printf(out,
		"Invalid rays rejected: %zu (%zu invalid partitions)\n",
		run.rejected_rays, run.invalid_partitions);
    } else if (!run.grid_passes.empty()) {
	const GridPass &final_pass = run.grid_passes.back();
	bu_vls_printf(out,
	    "Grid view volumes: %.9g %.9g %.9g mm^3\n",
	    final_pass.view_volume[0], final_pass.view_volume[1],
	    final_pass.view_volume[2]);
	bu_vls_printf(out, "Grid directional spread: %.9g mm\n",
	    final_pass.directional_spread);
	if (run.opts.sampler == GRID_ROTATED)
	    bu_vls_printf(out, "Grid orientation: azimuth %.9g deg, elevation %.9g deg\n",
		run.opts.azimuth_degrees, run.opts.elevation_degrees);
	if (run.observed_stability_evaluated)
	    bu_vls_printf(out, "Observed stability: %.9g mm\n",
		run.observed_stability);
	else if (run.opts.stability > 0.0)
	    bu_vls_printf(out, "Observed stability: unavailable\n");
	if (run.opts.stability > 0.0)
	    bu_vls_printf(out, "Stability target: %.9g mm%s\n",
		run.opts.stability,
		run.opts.stability_defaulted ? " (automatic)" : "");
	bu_vls_printf(out, "Stopping condition: %s\n",
	    grid_stop_reason_name(run.grid_stop_reason));
	if (run.deadline_us)
	    bu_vls_printf(out, "Deadline: %.3g ms, elapsed %.3g ms%s%s\n",
		run.opts.time_ms, run.elapsed_time_ms,
		run.deadline_limited ? ", final refinement limited" : "",
		run.deadline_hit ? ", reached" : "");
	if (run.discarded_grid_rays)
	    bu_vls_printf(out, "Incomplete refinement rays discarded: %zu\n",
		run.discarded_grid_rays);
    }
    if (!run.bad_materials.empty()) {
	bu_vls_printf(out, "Missing density or invalid LOS for:");
	for (const auto &name : run.bad_materials) bu_vls_printf(out, " %s", name.c_str());
	bu_vls_printf(out, "\n");
	return false;
    }
    std::vector<const struct region *> region_order;
    for (const auto &item : run.regions) region_order.push_back(item.first);
    std::sort(region_order.begin(), region_order.end(),
	[](const struct region *a, const struct region *b) {
	    const int cmp = bu_strcmp(a->reg_name, b->reg_name);
	    return cmp < 0 || (cmp == 0 && a->reg_bit < b->reg_bit);
	});
    std::set<std::string> paths;
    std::map<std::string, size_t> path_counts;
    for (const auto &item : run.regions) {
	paths.insert(item.first->reg_name);
	path_counts[item.first->reg_name]++;
    }
    for (const auto &issue : run.issues) {
	paths.insert(issue.first);
	if (!issue.second.empty()) paths.insert(issue.second);
    }
    for (const auto &group : run.groups) {
	const Issue &example = run.issues[group.second.second];
	const std::string first = path_counts[example.first] > 1 ?
	    example.first + " [region " + std::to_string(example.first_bit) + "]" :
	    summary_path(run.dbip, example.first, paths);
	const std::string second = example.second.empty() ? "" :
	    (path_counts[example.second] > 1 ?
		example.second + " [region " + std::to_string(example.second_bit) + "]" :
		summary_path(run.dbip, example.second, paths));
	const char *extent = (example.type == "gap" || example.type == "internal-void") ? "gap width" :
	    (example.type == "adjacent-air" ? "separation" :
	    (example.type == "exposed-air" ? "air path length" : "overlap depth"));
	const char *join = example.type == "gap" ? " -> " : " and ";
	bu_vls_printf(out, "%s: %s%s%s (%zu observations, largest %s %.6g mm; e.g. %.6g %.6g %.6g)\n",
	    example.type.c_str(), first.c_str(), second.empty() ? "" : join,
	    second.c_str(), group.second.first, extent, example.depth,
	    example.start[0], example.start[1], example.start[2]);
    }
    if (run.opts.json_path.empty()) {
        if (!run.opts.invalid_path.empty()) {
            nlohmann::json invalid;
            invalid["schema_version"] = 2;
            invalid["model"] = run.opts.objects;
            invalid["rays"] = run.invalid_rays;
            if (!write_json_file(out, run.opts.invalid_path, invalid,
                    "invalid-ray"))
                return false;
        }
        return true;
    }
    nlohmann::json j;
    j["schema_version"] = 3;
    j["sampler"] = sampler_name(run.opts.sampler);
    j["sequence"] = sequence_name;
    j["ray_count"] = run.ray_id;
    j["accepted_ray_count"] = crofton ?
	nlohmann::json(run.accepted_rays) : nlohmann::json(run.ray_id);
    j["objects"] = run.opts.objects;
    const bool unlimited_rays = crofton && !run.opts.rays_set &&
        run.opts.time_ms > 0.0 &&
        (!run.opts.uncertainty || run.opts.relative_error > 0.0 ||
            !run.opts.absolute_error.empty());
    j["settings"] = {{"rays", !crofton || unlimited_rays ?
	    nlohmann::json(nullptr) : nlohmann::json(run.opts.rays)},
        {"spacing_mm", run.opts.spacing},
	{"spacing_defaulted", run.opts.spacing_defaulted},
	{"tolerance_mm", run.opts.tolerance},
	{"refine_levels", run.opts.refine_levels},
	{"refine_levels_set", run.opts.refine_set},
	{"seed", run.opts.seed},
	{"azimuth_degrees", run.opts.sampler == GRID_ROTATED ?
	    nlohmann::json(run.opts.azimuth_degrees) : nlohmann::json(nullptr)},
	{"elevation_degrees", run.opts.sampler == GRID_ROTATED ?
	    nlohmann::json(run.opts.elevation_degrees) : nlohmann::json(nullptr)},
	{"targeted_overlap", run.targeted_overlap},
	{"overlap_candidate_count", run.overlap_candidate_count},
	{"stability_mm", run.opts.stability},
	{"stability_defaulted", run.opts.stability_defaulted},
	{"time_ms", run.opts.time_ms},
	{"time_defaulted", run.opts.time_defaulted},
	{"stopping_condition", run.opts.uncertainty ?
	    "none" :
	    (crofton ? crofton_stop_reason_name(run.crofton_stop_reason) :
		grid_stop_reason_name(run.grid_stop_reason))},
	{"observed_stability_mm", run.observed_stability_evaluated ?
	    nlohmann::json(run.observed_stability) : nlohmann::json(nullptr)},
	{"invalid_partition_count", run.invalid_partitions},
	{"invalid_ray_count", run.rejected_rays},
	{"discarded_grid_rays", run.discarded_grid_rays}};
    j["settings"]["line_domain"] = crofton ?
        nlohmann::json(!run.targeted_overlap &&
            run.opts.line_domain == RT_CROFTON_DOMAIN_BOX ? "box" : "sphere") :
        nlohmann::json(nullptr);
    j["settings"]["plot_mode"] = plot_enabled(run) ?
	nlohmann::json(run.opts.plot_mode == PLOT_ALL ? "all" :
	    "representative") : nlohmann::json(nullptr);
    j["settings"]["plot_resolution_mm"] =
	plot_enabled(run) && run.opts.plot_mode == PLOT_REPRESENTATIVE ?
	nlohmann::json(run.plot_bin_size) : nlohmann::json(nullptr);
    j["settings"]["plot_view"] = run.opts.plot_view;
    j["settings"]["plot_prefix"] = run.opts.plot_prefix.empty() ?
	nlohmann::json(nullptr) : nlohmann::json(run.opts.plot_prefix);
    j["grid_view_directions"] = nlohmann::json::array();
    if (!crofton) {
	for (const auto &direction : run.grid_directions)
	    j["grid_view_directions"].push_back(direction);
    }
    j["sampling_uncertainty"] = {
        {"enabled", run.opts.uncertainty},
        {"confidence", REPORT_CONFIDENCE},
        {"coverage", "pointwise"},
        {"centroid_coverage", "joint_hotelling_t2_enclosing_sphere"},
        {"volume_centroid_coverage",
	    "joint_hotelling_t2_enclosing_sphere"},
        {"replicates", run.opts.uncertainty ?
            UNCERTAINTY_REPLICATES : 0},
        {"relative_error_target", run.opts.relative_error > 0.0 ?
            nlohmann::json(run.opts.relative_error) : nlohmann::json(nullptr)},
        {"absolute_error_targets", run.opts.absolute_error},
        {"accuracy_scope", run.opts.accuracy_scope_all ? "all" : "model"},
        {"accuracy_status", run.opts.uncertainty ?
            run.accuracy_status : "not_requested"},
        {"pilot_rays", run.pilot_rays},
        {"pilot_time_ms", run.pilot_time_ms},
        {"pilot_throughput_rays_per_second",
            run.pilot_throughput_rays_per_second > 0.0 ?
            nlohmann::json(run.pilot_throughput_rays_per_second) :
            nlohmann::json(nullptr)},
        {"forecast_production_rays", run.forecast_production_rays},
        {"planned_production_rays", run.planned_production_rays},
        {"production_rays", run.production_rays},
        {"production_time_ms", run.production_time_ms},
        {"unused_rays", run.unused_rays},
        {"planning_safety_factor", run.pilot_rays ?
            nlohmann::json(ADAPTIVE_PLANNING_SAFETY_FACTOR) :
            nlohmann::json(nullptr)},
        {"deadline_ms", run.deadline_us ?
            nlohmann::json(run.opts.time_ms) : nlohmann::json(nullptr)},
        {"elapsed_time_ms", run.elapsed_time_ms},
        {"deadline_limited", run.deadline_limited},
        {"deadline_hit", run.deadline_hit},
        {"ray_limit_limited", run.ray_limit_limited},
        {"intervals", nlohmann::json::array()},
        {"centroid_regions", nlohmann::json::array()},
        {"volume_centroid_regions", nlohmann::json::array()}};
    for (const auto &interval : run.uncertainty) {
        j["sampling_uncertainty"]["intervals"].push_back({
            {"metric", interval.metric},
            {"estimate", interval.available ?
                nlohmann::json(interval.estimate) : nlohmann::json(nullptr)},
            {"half_width", interval.available ?
                nlohmann::json(interval.half_width) :
                nlohmann::json(nullptr)},
            {"target_tolerance", interval.target_applies ?
                nlohmann::json(interval.target_tolerance) :
                nlohmann::json(nullptr)},
            {"target_met", interval.target_applies ?
                nlohmann::json(interval.target_met) :
                nlohmann::json(nullptr)}});
    }
    for (const auto &region : run.centroid_uncertainty) {
        const char *collection =
	    region.metric.find(".volume_centroid_mm") != std::string::npos ?
	    "volume_centroid_regions" : "centroid_regions";
        j["sampling_uncertainty"][collection].push_back({
            {"metric", region.metric},
            {"estimate_mm", region.available ?
                nlohmann::json(region.estimate) : nlohmann::json(nullptr)},
            {"radius_mm", region.available ?
                nlohmann::json(region.radius) : nlohmann::json(nullptr)},
            {"target_tolerance", region.target_applies ?
                nlohmann::json(region.target_tolerance) :
                nlohmann::json(nullptr)},
            {"target_met", region.target_applies ?
                nlohmann::json(region.target_met) :
                nlohmann::json(nullptr)}});
    }
    j["grid_refinement"] = nlohmann::json::array();
    for (size_t i = 0; i < run.grid_passes.size(); i++) {
        const GridPass &pass = run.grid_passes[i];
        nlohmann::json entry = {
            {"level", i}, {"spacing_mm", pass.spacing},
            {"ray_count", pass.ray_count},
	    {"elapsed_time_ms", pass.elapsed_time_ms},
	    {"view_volumes_mm3", pass.view_volume},
	    {"directional_spread_mm", pass.directional_spread},
	    {"phase_u", pass.phase_u}, {"phase_v", pass.phase_v},
	    {"refinement_stability_mm", pass.refinement_evaluated ?
		nlohmann::json(pass.refinement_stability) :
		nlohmann::json(nullptr)},
	    {"stable_intervals", pass.stable_intervals}};
        if (run.opts.measures & VOLUME) entry["volume_mm3"] = pass.volume;
        if (run.opts.measures & MASS) entry["mass_g"] = pass.mass;
        if (run.opts.measures & AREA) entry["area_mm2"] = pass.area;
        if (i) {
            const GridPass &previous = run.grid_passes[i - 1];
            if (run.opts.measures & VOLUME)
                entry["volume_change_mm3"] =
                    fabs(pass.volume - previous.volume);
            if (run.opts.measures & MASS)
                entry["mass_change_g"] = fabs(pass.mass - previous.mass);
            if (run.opts.measures & AREA)
                entry["area_change_mm2"] = fabs(pass.area - previous.area);
        }
        j["grid_refinement"].push_back(entry);
    }
    j["measurement_conventions"] = {
	{"modeled_air", run.opts.include_air ? "included" : "excluded"},
	{"surface_area", "region partition boundaries"},
	{"volume_centroid", "geometric volume centroid"},
	{"inertia_reference", "centroid"},
	{"inertia_axes", "model axes"}};
    j["overlap_candidates"] = nlohmann::json::array();
    for (const auto &candidate : run.candidate_results) {
	nlohmann::json entry = {
	    {"paths", {candidate.first, candidate.second}},
	    {"region_bits", {candidate.first_bit, candidate.second_bit}},
	    {"allocated_rays", candidate.allocated_rays},
	    {"fired_rays", candidate.fired_rays},
	    {"overlap_events", candidate.overlap_events},
	    {"status", candidate.fired_rays ? "sampled" : "unsampled"},
	    {"stability_mm", candidate.stability_evaluated ?
		nlohmann::json(candidate.stability_mm) : nlohmann::json(nullptr)},
	    {"stability_reached", candidate.stability_reached},
	    {"calibration_reached", candidate.calibration_reached},
	    {"box_volume_error", candidate.fired_rays ?
		nlohmann::json(candidate.volume_error) : nlohmann::json(nullptr)},
	    {"box_area_error", candidate.fired_rays ?
		nlohmann::json(candidate.area_error) : nlohmann::json(nullptr)},
	    {"box_direction_ray_counts", candidate.direction_rays},
	    {"event_probability_upper_bound_95",
		candidate.event_probability_bound_available ?
		nlohmann::json(candidate.event_probability_upper_bound) :
		nlohmann::json(nullptr)}};
	j["overlap_candidates"].push_back(entry);
    }
    j["model"] = metric_json(total, run.opts.measures);
    if (run.opts.measures & BOUNDS) {
	const std::array<double, 3> minimum = {{run.grid_min[X],
	    run.grid_min[Y], run.grid_min[Z]}};
	const std::array<double, 3> maximum = {{run.grid_max[X],
	    run.grid_max[Y], run.grid_max[Z]}};
	const std::array<double, 3> span = {{maximum[X] - minimum[X],
	    maximum[Y] - minimum[Y], maximum[Z] - minimum[Z]}};
	j["bounds"] = {{"minimum_mm", minimum}, {"maximum_mm", maximum},
	    {"span_mm", span},
	    {"face_areas_mm2", {span[Y] * span[Z], span[Z] * span[X],
		span[X] * span[Y]}}};
    }
    j["object_results"] = nlohmann::json::array();
    if (object_membership_clear) {
	for (const auto &item : object_totals) {
	    nlohmann::json entry = metric_json(item.second, run.opts.measures);
	    entry["object"] = item.first;
	    j["object_results"].push_back(entry);
	}
    } else {
	j["object_rollup_status"] = "ambiguous membership";
    }
    j["regions"] = nlohmann::json::array();
    for (const struct region *region : region_order) {
	nlohmann::json entry = metric_json(run.regions.at(region), run.opts.measures);
	entry["path"] = region->reg_name;
	entry["instance_number"] = region->reg_instnum;
	entry["region_bit"] = region->reg_bit;
	j["regions"].push_back(entry);
    }
    j["observations"] = nlohmann::json::array();
    for (const auto &issue : run.issues) {
	j["observations"].push_back({{"type", issue.type},
	    {"paths", {issue.first, issue.second}},
	    {"instance_numbers", {issue.first_instance, issue.second_instance}},
	    {"region_bits", {issue.first_bit, issue.second_bit}},
	    {"depth_mm", issue.depth},
	    {"start_point_mm", issue.start}, {"end_point_mm", issue.end},
            {"ray_origin_mm", issue.ray_origin},
	    {"ray_direction", issue.ray_direction}, {"ray_id", issue.ray_id}});
    }
    if (!write_json_file(out, run.opts.json_path, j, "JSON"))
        return false;
    if (!run.opts.invalid_path.empty()) {
        nlohmann::json invalid;
        invalid["schema_version"] = 2;
        invalid["model"] = run.opts.objects;
        invalid["rays"] = run.invalid_rays;
        if (!write_json_file(out, run.opts.invalid_path, invalid,
                "invalid-ray")) {
            bu_vls_printf(out,
                "JSON output was published before invalid-ray output failed.\n");
            return false;
        }
    }
    return true;
}

static bool
set_sampling_bounds(Run &run)
{
    point_t bounds_min, bounds_max;
    bool have_bounds = false;
    struct region *region;

    /* librt keeps half-spaces in the prepared model for Boolean evaluation.
     * Region-tree bounds retain finite intersections and subtractions while
     * still identifying results that are genuinely unbounded. */
    VSETALL(bounds_min, MAX_FASTF);
    VSETALL(bounds_max, -MAX_FASTF);
    for (BU_LIST_FOR (region, region, &run.rtip->HeadRegion)) {
	point_t region_min, region_max;
	bool empty = false;

	if (!region->reg_treetop ||
	    rt_bound_tree(region->reg_treetop, region_min, region_max) < 0) {
	    bu_vls_printf(run.result, "Cannot determine bounds for region %s.\n",
		region->reg_name);
	    return false;
	}
	for (int axis = 0; axis < 3; axis++) {
	    if (INVALID(region_min[axis]) || INVALID(region_max[axis])) {
		bu_vls_printf(run.result,
		    "Cannot analyze unbounded region %s.\n", region->reg_name);
		return false;
	    }
	    if (region_min[axis] > region_max[axis]) empty = true;
	}
	if (empty) continue;
	VMIN(bounds_min, region_min);
	VMAX(bounds_max, region_max);
	have_bounds = true;
    }
    if (!have_bounds) {
	bu_vls_printf(run.result,
	    "Cannot determine finite sampling bounds for selected objects.\n");
	return false;
    }
    VMOVE(run.grid_min, bounds_min);
    VMOVE(run.grid_max, bounds_max);
    return true;
}

} // namespace

extern "C" int
analyze_gqa_model_argument(int argc, const char *argv[])
{
    std::vector<const char *> args;
    if (analysis_positionals(argc, argv, args) < 1) return -1;
    for (int i = 2; i < argc; i++)
	if (argv[i] == args[0]) return i;
    return -1;
}

extern "C" int
analyze_gqa_object_count(int argc, const char *argv[])
{
    std::vector<const char *> args;
    return analysis_positionals(argc, argv, args);
}

extern "C" int
analyze_gqa(const struct analyze_gqa_context *context, int argc,
    const char *argv[])
{
    if (!context || !context->dbip || !context->result)
	return ANALYZE_ERROR;
    bu_vls_trunc(context->result, 0);
    Run run;
    run.dbip = context->dbip;
    run.result = context->result;
    if (!parse_options(run.dbip, run.result, argc, argv, run.opts))
	return ANALYZE_ERROR;
    if (run.opts.plot_view && !context->report_plot) {
	bu_vls_printf(run.result,
	    "--plot-view requires a caller with an active drawable view.\n");
	return ANALYZE_ERROR;
    }
    run.report_plot = run.opts.plot_view ? context->report_plot : NULL;
    run.plot_data = context->plot_data;
    if (run.report_plot) {
	const analyze_gqa_plot_batch clear = {
	    ANALYZE_GQA_PLOT_REPLACE, NULL, 0};
	run.report_plot(&clear, run.plot_data);
    }
    const bool accuracy_requested = run.opts.relative_error > 0.0 ||
        !run.opts.absolute_error.empty();
    const bool crofton = run.opts.sampler == CROFTON;
    const int sampled_measures =
	VOLUME | MASS | AREA | CENTROID | MOMENTS | VOLUME_CENTROID;
    const bool sampling_requested =
	(run.opts.measures & sampled_measures) || run.opts.checks;
    const bool resource_control_set = crofton ? run.opts.rays_set :
	run.opts.refine_set;
    const bool default_control_eligible =
        sampling_requested && run.opts.checks == 0 &&
	!resource_control_set && (!run.opts.uncertainty || accuracy_requested);
    if (default_control_eligible && !run.opts.time_set) {
	run.opts.time_ms = crofton ? DEFAULT_CROFTON_TIME_MS :
	    DEFAULT_GRID_TIME_MS;
	run.opts.time_defaulted = true;
    }
    if (default_control_eligible && !run.opts.uncertainty &&
        !run.opts.stability_set)
        run.opts.stability_defaulted = true;
    run.analysis_start_us = bu_gettime();
    run.last_progress_us = run.analysis_start_us;
    run.report_progress = context->report_progress;
    run.progress_data = context->progress_data;
    if (run.opts.time_ms > 0.0) {
        const double duration_us = run.opts.time_ms * 1000.0;
        const int64_t maximum_deadline =
            std::numeric_limits<int64_t>::max();
        run.deadline_us = duration_us >= static_cast<double>(
            maximum_deadline - run.analysis_start_us) ? maximum_deadline :
            run.analysis_start_us + static_cast<int64_t>(duration_us);
    }
    run.rtip = rt_i_create(run.dbip);
    if (!run.rtip) {
	bu_vls_printf(run.result, "Cannot create raytrace instance.\n");
	if (run.densities) analyze_densities_destroy(run.densities);
	return ANALYZE_ERROR;
    }
    run.rtip->useair = 1;
    bool valid = true;
    for (const auto &name : run.opts.objects) {
	if (rt_gettree(run.rtip, name.c_str()) < 0) {
	    bu_vls_printf(run.result, "Cannot load %s\n", name.c_str());
	    valid = false;
	    break;
	}
    }
    if (valid) {
	rt_prep_parallel(run.rtip, bu_avail_cpus());
	valid = prepare_materials(run, context);
	if (valid) valid = set_sampling_bounds(run);
	if (valid && plot_enabled(run)) {
	    vect_t diagonal;
	    VSUB2(diagonal, run.grid_max, run.grid_min);
	    const double diagonal_length = MAGNITUDE(diagonal);
	    run.plot_bin_size = run.opts.plot_resolution > 0.0 ?
		run.opts.plot_resolution : diagonal_length /
		DEFAULT_PLOT_BINS_PER_DIAGONAL;
	    if (!(run.plot_bin_size > 0.0) ||
		!std::isfinite(run.plot_bin_size))
		run.plot_bin_size = BN_TOL_DIST;
	    valid = open_plot_files(run);
	}
	if (valid && run.opts.stability_defaulted) {
	    double smallest_span = std::numeric_limits<double>::infinity();
	    for (int axis = 0; axis < 3; axis++) {
		const double span = run.grid_max[axis] - run.grid_min[axis];
		if (std::isfinite(span) && span > 0.0)
		    smallest_span = std::min(smallest_span, span);
	    }
	    if (!std::isfinite(smallest_span)) {
		bu_vls_printf(run.result,
		    "Cannot determine a finite model scale for automatic stability.\n");
		valid = false;
	    } else {
		/* BN_TOL_DIST is librt's practical Boolean distance tolerance.
		 * Scale sooner than that fixed floor would dominate a small but
		 * still traceable model's dimensions. */
		run.opts.stability = std::min(
		    AUTOMATIC_TOLERANCE_STABILITY_SCALE * BN_TOL_DIST,
		    AUTOMATIC_SMALL_MODEL_STABILITY_SCALE * smallest_span);
	    }
	}
	if (valid && !crofton && !run.opts.spacing_set) {
	    vect_t diagonal;
	    VSUB2(diagonal, run.grid_max, run.grid_min);
	    const double scale_spacing = MAGNITUDE(diagonal) /
		DEFAULT_GRID_SAMPLES_PER_DIAGONAL;
	    if (!std::isfinite(scale_spacing)) {
		bu_vls_printf(run.result,
		    "Cannot determine a finite model scale for grid spacing.\n");
		valid = false;
	    } else {
		run.opts.spacing = std::max(DEFAULT_GRID_SPACING,
		    scale_spacing);
		run.opts.spacing_defaulted = true;
	    }
	}
	if (valid) {
	    struct region *region;
	    for (BU_LIST_FOR (region, region, &run.rtip->HeadRegion))
		run.regions.emplace(region, Metric());
	    if (run.regions.empty()) {
		bu_vls_printf(run.result,
		    "No regions found in selected objects.\n");
		valid = false;
	    } else {
		if (sampling_requested)
		    valid = crofton ? run_crofton(run) : run_grid(run);
	    }
	}
    }
    if (valid && plot_enabled(run)) publish_plot(run, true, true);
    close_plot_files(run);
    if (run.plot_error) {
	bu_vls_printf(run.result, "Failed while writing analysis plot output.\n");
	valid = false;
    }
    if (valid) valid = report(run);
    if (!finish_plot_files(run, valid)) {
	if (valid && (!run.opts.json_path.empty() || !run.opts.invalid_path.empty()))
	    bu_vls_printf(run.result,
		"Analysis reports were published before plot output failed.\n");
	valid = false;
    }
    rt_i_destroy(run.rtip);
    if (run.densities) analyze_densities_destroy(run.densities);
    return valid ? ANALYZE_OK : ANALYZE_ERROR;
}

/*
 * Local Variables:
 * tab-width: 8
 * mode: C++
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
