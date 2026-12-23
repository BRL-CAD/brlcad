/*                        D I F F . C P P
 * BRL-CAD
 *
 * Copyright (c) 2004-2026 United States Government as represented by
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
/** @file nirt/diff.cpp
 *
 * Interactive comparison and replay of rtcmp NDJSON shot records.
 *
 * The diff command is intended to localize raytrace behavior changes, not
 * merely establish that two serialized results differ.  A record source is
 * indexed once by ray origin and direction while its NDJSON records remain
 * on disk.  With two sources, matching rays are compared directly.  With one
 * source, each recorded ray is replayed exactly against the active geometry
 * and compared with the resulting partitions.  Exact replay deliberately
 * bypasses NIRT backout so the recorded origin remains suitable for debugger
 * reproduction.  Live comparison is limited to evaluated partitions because
 * ordinary NIRT output cannot observe rtcmp primitive-capture metadata.
 *
 * Comparison treats a shot as topology along a directed ray.  Segment entry
 * and exit distances become ordered boundary events, coincident events are
 * grouped, and a monotonic minimum-cost alignment pairs nearby boundaries.
 * The cost first minimizes unmatched boundaries and then their displacement.
 * This prevents one inserted, removed, or shifted boundary from making every
 * subsequent line-of-sight value appear different.  Between aligned
 * boundaries, the active region or primitive sets identify interval changes;
 * at aligned boundaries, optional normals, surfaces, transforms, and evaluated
 * partition contributors identify changes in the transition itself.  Missing
 * optional contributor metadata is ignored so older rtcmp records remain
 * comparable with newer ones.
 *
 * Reports describe the smallest useful neighborhood of each change: the old
 * and new transition distances, what enters or exits there, and the attributes
 * that distinguish them.  They favor localized evidence over inferred cause;
 * for example, a contributor or normal change is reported as observed rather
 * than diagnosed as a Boolean or primitive bug.  Configurable tolerances and
 * comparison layers suppress irrelevant numerical noise, while replay lets a
 * developer reproduce the selected ray and investigate the reported boundary
 * in a debugger.
 */

#include "common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <limits>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "bu/cmd.h"
#include "../libbu/json.hpp"
#include "nirt_private.h"
#include "nirt_impl.h"

namespace {

enum class segment_type { partition, primitive };

struct boundary_source {
    bool present = false;
    std::string name;
    std::array<double, ELEMENTS_PER_MAT> transform{};
    int surface = 0;
};

struct shot_segment {
    segment_type type = segment_type::partition;
    std::string name;
    double in_dist = 0.0;
    double out_dist = 0.0;
    point_t in = VINIT_ZERO;
    point_t out = VINIT_ZERO;
    vect_t in_normal = VINIT_ZERO;
    vect_t out_normal = VINIT_ZERO;
    std::array<double, ELEMENTS_PER_MAT> transform{};
    int in_surfno = 0;
    int out_surfno = 0;
    bool geometry_valid = true;
    boundary_source in_source;
    boundary_source out_source;
};

struct shot_record {
    point_t origin = VINIT_ZERO;
    vect_t direction = VINIT_ZERO;
    std::vector<shot_segment> partitions;
    std::vector<shot_segment> primitives;
    bool primitive_schema = false;
};

struct shot_source {
    std::string filename;
    mutable std::ifstream input;
    std::vector<std::streamoff> offsets;
    std::vector<std::string> keys;
    std::unordered_map<std::string, size_t> positions;
    bool has_primitives = false;
};

struct shot_pair {
    size_t left = std::numeric_limits<size_t>::max();
    size_t right = std::numeric_limits<size_t>::max();
};

struct diff_result {
    bool different = false;
    std::vector<std::string> lines;
};

struct boundary_event {
    const shot_segment *segment = nullptr;
    bool entering = false;
};

struct boundary_group {
    double distance = 0.0;
    std::vector<boundary_event> events;
};

struct merged_boundary {
    double distance = 0.0;
    const boundary_group *left = nullptr;
    const boundary_group *right = nullptr;
};

enum class boundary_alignment { none, match, left_only, right_only };

struct boundary_alignment_cost {
    size_t unmatched = std::numeric_limits<size_t>::max();
    double distance = std::numeric_limits<double>::infinity();
    boundary_alignment step = boundary_alignment::none;
};

constexpr size_t NO_SHOT = std::numeric_limits<size_t>::max();

double
json_number(const nlohmann::json &value)
{
    if (value.is_number()) return value.get<double>();
    if (!value.is_string()) throw std::invalid_argument("expected a number");
    const std::string text = value.get<std::string>();
    size_t consumed = 0;
    const double number = std::stod(text, &consumed);
    if (consumed != text.size()) throw std::invalid_argument("invalid numeric string");
    return number;
}

void
json_vector(const nlohmann::json &value, fastf_t *vector)
{
    vector[X] = json_number(value.at("X"));
    vector[Y] = json_number(value.at("Y"));
    vector[Z] = json_number(value.at("Z"));
    if (!std::isfinite(vector[X]) || !std::isfinite(vector[Y]) ||
	!std::isfinite(vector[Z]))
	throw std::invalid_argument("non-finite vector component");
}

void
json_transform(const nlohmann::json &value, std::array<double, ELEMENTS_PER_MAT> &transform)
{
    if (value.size() != transform.size()) throw std::invalid_argument("invalid transform");
    for (size_t i = 0; i < transform.size(); ++i) {
	transform[i] = json_number(value.at(i));
	if (!std::isfinite(transform[i])) throw std::invalid_argument("non-finite transform");
    }
}

boundary_source
json_boundary_source(const nlohmann::json &value)
{
    boundary_source source;
    source.present = true;
    source.name = value.at("primitive").get<std::string>();
    json_transform(value.at("transform"), source.transform);
    source.surface = value.at("surface").get<int>();
    return source;
}

std::string
ray_key(const fastf_t *origin, const fastf_t *direction)
{
    auto canonical_zero = [](double value) {
	return std::fpclassify(value) == FP_ZERO ? 0.0 : value;
    };
    std::ostringstream key;
    key.imbue(std::locale::classic());
    key << std::hexfloat << canonical_zero(origin[X]) << ','
	<< canonical_zero(origin[Y]) << ',' << canonical_zero(origin[Z]) << ','
	<< canonical_zero(direction[X]) << ',' << canonical_zero(direction[Y]) << ','
	<< canonical_zero(direction[Z]);
    return key.str();
}

shot_record
parse_shot(const std::string &line)
{
    const nlohmann::json json = nlohmann::json::parse(line);
    shot_record shot;
    json_vector(json.at("ray_pt"), shot.origin);
    json_vector(json.at("ray_dir"), shot.direction);
    if (!std::isfinite(shot.origin[X]) || !std::isfinite(shot.origin[Y]) ||
	!std::isfinite(shot.origin[Z]) || !std::isfinite(shot.direction[X]) ||
	!std::isfinite(shot.direction[Y]) || !std::isfinite(shot.direction[Z]) ||
	ZERO(MAGSQ(shot.direction)))
	throw std::invalid_argument("invalid ray");
    for (const auto &item : json.at("partitions")) {
	shot_segment segment;
	segment.name = item.at("region").get<std::string>();
	segment.in_dist = json_number(item.at("in_dist"));
	segment.out_dist = json_number(item.at("out_dist"));
	if (!std::isfinite(segment.in_dist) || !std::isfinite(segment.out_dist) ||
	    segment.out_dist < segment.in_dist)
	    throw std::invalid_argument("invalid partition interval");
	json_vector(item.at("in_pt"), segment.in);
	json_vector(item.at("out_pt"), segment.out);
	json_vector(item.at("in_norm"), segment.in_normal);
	json_vector(item.at("out_norm"), segment.out_normal);
	const bool has_in_source = item.contains("in_source");
	const bool has_out_source = item.contains("out_source");
	if (has_in_source != has_out_source)
	    throw std::invalid_argument("incomplete partition source metadata");
	if (has_in_source) {
	    segment.in_source = json_boundary_source(item.at("in_source"));
	    segment.out_source = json_boundary_source(item.at("out_source"));
	}
	shot.partitions.push_back(std::move(segment));
    }
    shot.primitive_schema = json.contains("segments");
    if (!shot.primitive_schema) return shot;
    for (const auto &item : json.at("segments")) {
	shot_segment segment;
	segment.type = segment_type::primitive;
	segment.name = item.at("primitive").get<std::string>();
	segment.in_dist = json_number(item.at("in_dist"));
	segment.out_dist = json_number(item.at("out_dist"));
	if (!std::isfinite(segment.in_dist) || !std::isfinite(segment.out_dist) ||
	    segment.out_dist < segment.in_dist)
	    throw std::invalid_argument("invalid primitive interval");
	json_transform(item.at("transform"), segment.transform);
	segment.in_surfno = item.at("in_surfno").get<int>();
	segment.out_surfno = item.at("out_surfno").get<int>();
	segment.geometry_valid = !item.at("in_norm").is_null();
	if (segment.geometry_valid) {
	    json_vector(item.at("in_pt"), segment.in);
	    json_vector(item.at("out_pt"), segment.out);
	    json_vector(item.at("in_norm"), segment.in_normal);
	    json_vector(item.at("out_norm"), segment.out_normal);
	} else if (!item.at("out_norm").is_null() || !item.at("in_pt").is_null() ||
	    !item.at("out_pt").is_null()) {
	    throw std::invalid_argument("inconsistent primitive geometry");
	}
	shot.primitives.push_back(std::move(segment));
    }
    return shot;
}

bool
index_source(shot_source &source, const char *filename, std::string &error)
{
    source = shot_source{};
    source.input.open(filename, std::ios::binary);
    if (!source.input.is_open()) {
	error = std::string("could not open ") + filename;
	return false;
    }
    source.filename = filename;
    bool schema_seen = false;
    std::string line;
    size_t line_number = 0;
    while (true) {
	const std::streamoff offset = source.input.tellg();
	if (!std::getline(source.input, line)) break;
	++line_number;
	if (line.empty()) continue;
	try {
	    shot_record shot = parse_shot(line);
	    const bool primitives = shot.primitive_schema;
	    if (schema_seen && primitives != source.has_primitives)
		throw std::invalid_argument("mixed primitive capture formats");
	    schema_seen = true;
	    source.has_primitives = primitives;
	    const std::string key = ray_key(shot.origin, shot.direction);
	    if (source.positions.find(key) != source.positions.end())
		throw std::invalid_argument("duplicate ray");
	    source.positions[key] = source.offsets.size();
	    source.offsets.push_back(offset);
	    source.keys.push_back(key);
	} catch (const std::exception &exception) {
	    std::ostringstream message;
	    message << filename << ':' << line_number << ": " << exception.what();
	    error = message.str();
	    return false;
	}
    }
    if (!source.offsets.empty()) return true;
    error = std::string(filename) + " contains no shot records";
    return false;
}

bool
read_shot(const shot_source &source, size_t index, shot_record &shot, std::string &error)
{
    if (index >= source.offsets.size()) {
	error = "shot index is out of range";
	return false;
    }
    if (!source.input.is_open()) {
	error = std::string("shot input is not open: ") + source.filename;
	return false;
    }
    source.input.clear();
    source.input.seekg(source.offsets[index]);
    std::string line;
    if (!std::getline(source.input, line)) {
	error = "could not read indexed shot record";
	return false;
    }
    try {
	shot = parse_shot(line);
    } catch (const std::exception &exception) {
	error = exception.what();
	return false;
    }
    return true;
}

bool
near_number(double left, double right, double tolerance)
{
    if (std::isnan(left) || std::isnan(right)) return std::isnan(left) && std::isnan(right);
    if (std::isinf(left) || std::isinf(right))
	return std::isinf(left) && std::isinf(right) && std::signbit(left) == std::signbit(right);
    return std::fabs(left - right) <= tolerance;
}

bool
near_vector(const fastf_t *left, const fastf_t *right, double tolerance)
{
    return near_number(left[X], right[X], tolerance) &&
	near_number(left[Y], right[Y], tolerance) &&
	near_number(left[Z], right[Z], tolerance);
}

bool
near_transform(const std::array<double, ELEMENTS_PER_MAT> &left,
	const std::array<double, ELEMENTS_PER_MAT> &right, double tolerance)
{
    for (size_t i = 0; i < left.size(); ++i)
	if (!near_number(left[i], right[i], tolerance)) return false;
    return true;
}

bool
same_boundary_source(const boundary_source &left, const boundary_source &right,
	double tolerance)
{
    if (!left.present || !right.present) return true;
    return left.name == right.name && left.surface == right.surface &&
	near_transform(left.transform, right.transform, tolerance);
}

bool
same_segment(const shot_segment &left, const shot_segment &right, double tolerance)
{
    if (left.type != right.type || left.name != right.name) return false;
    if (left.type == segment_type::partition) return true;
    if (left.geometry_valid != right.geometry_valid) return false;
    return near_transform(left.transform, right.transform, tolerance);
}

std::string
segment_label(const shot_segment &segment)
{
    return (segment.type == segment_type::partition ? "region " : "primitive ") + segment.name;
}

std::vector<const shot_segment *>
active_segments(const std::vector<shot_segment> &segments, double distance)
{
    std::vector<const shot_segment *> active;
    for (const shot_segment &segment : segments)
	if (distance > segment.in_dist && distance < segment.out_dist) active.push_back(&segment);
    return active;
}

bool
same_active_set(const std::vector<const shot_segment *> &left,
	const std::vector<const shot_segment *> &right, double tolerance)
{
    if (left.size() != right.size()) return false;
    std::vector<bool> used(right.size(), false);
    for (const shot_segment *left_segment : left) {
	bool found = false;
	for (size_t i = 0; i < right.size(); ++i) {
	    if (!used[i] && same_segment(*left_segment, *right[i], tolerance)) {
		used[i] = true;
		found = true;
		break;
	    }
	}
	if (!found) return false;
    }
    return true;
}

std::string
active_labels(const std::vector<const shot_segment *> &segments)
{
    if (segments.empty()) return "empty";
    std::vector<std::string> labels;
    for (const shot_segment *segment : segments) labels.push_back(segment_label(*segment));
    std::sort(labels.begin(), labels.end());
    std::ostringstream output;
    for (size_t i = 0; i < labels.size(); ++i) {
	if (i) output << ", ";
	output << labels[i];
    }
    return output.str();
}

std::string
distance_label(double distance)
{
    std::ostringstream output;
    output << std::setprecision(17) << distance;
    return output.str();
}

std::vector<boundary_group>
make_boundaries(const std::vector<shot_segment> &segments)
{
    std::vector<std::pair<double, boundary_event>> events;
    for (const shot_segment &segment : segments) {
	events.push_back({segment.in_dist, {&segment, true}});
	events.push_back({segment.out_dist, {&segment, false}});
    }
    std::sort(events.begin(), events.end(), [](const auto &left, const auto &right) {
	return left.first < right.first;
    });

    std::vector<boundary_group> groups;
    for (const auto &event : events) {
	const double scale = std::max({1.0, std::fabs(event.first),
		groups.empty() ? 1.0 : std::fabs(groups.back().distance)});
	if (groups.empty() || std::fabs(event.first - groups.back().distance) >
		std::numeric_limits<double>::epsilon() * scale * 8.0) {
	    groups.push_back({event.first, {}});
	}
	groups.back().events.push_back(event.second);
    }
    return groups;
}

std::vector<merged_boundary>
merge_boundaries(const std::vector<boundary_group> &left,
	const std::vector<boundary_group> &right, double tolerance)
{
    const size_t columns = right.size() + 1;
    std::vector<boundary_alignment_cost> costs((left.size() + 1) * columns);
    auto cell = [&](size_t left_index, size_t right_index) -> boundary_alignment_cost & {
	return costs[left_index * columns + right_index];
    };
    auto improves = [](const boundary_alignment_cost &candidate, const boundary_alignment_cost &current) {
	return candidate.unmatched < current.unmatched ||
	    (candidate.unmatched == current.unmatched && candidate.distance < current.distance);
    };
    cell(0, 0) = {0, 0.0, boundary_alignment::none};
    for (size_t left_index = 0; left_index <= left.size(); ++left_index) {
	for (size_t right_index = 0; right_index <= right.size(); ++right_index) {
	    const boundary_alignment_cost current = cell(left_index, right_index);
	    if (current.unmatched == std::numeric_limits<size_t>::max()) continue;
	    if (left_index < left.size()) {
		boundary_alignment_cost candidate = {current.unmatched + 1, current.distance, boundary_alignment::left_only};
		if (improves(candidate, cell(left_index + 1, right_index)))
		    cell(left_index + 1, right_index) = candidate;
	    }
	    if (right_index < right.size()) {
		boundary_alignment_cost candidate = {current.unmatched + 1, current.distance, boundary_alignment::right_only};
		if (improves(candidate, cell(left_index, right_index + 1)))
		    cell(left_index, right_index + 1) = candidate;
	    }
	    if (left_index < left.size() && right_index < right.size()) {
		const double delta = std::fabs(left[left_index].distance - right[right_index].distance);
		if (delta <= tolerance) {
		    boundary_alignment_cost candidate = {current.unmatched, current.distance + delta, boundary_alignment::match};
		    if (improves(candidate, cell(left_index + 1, right_index + 1)))
			cell(left_index + 1, right_index + 1) = candidate;
		}
	    }
	}
    }

    std::vector<merged_boundary> merged;
    size_t left_index = left.size();
    size_t right_index = right.size();
    while (left_index || right_index) {
	switch (cell(left_index, right_index).step) {
	    case boundary_alignment::match:
		--left_index;
		--right_index;
		merged.push_back({0.5 * (left[left_index].distance + right[right_index].distance),
		    &left[left_index], &right[right_index]});
		break;
	    case boundary_alignment::left_only:
		--left_index;
		merged.push_back({left[left_index].distance, &left[left_index], nullptr});
		break;
	    case boundary_alignment::right_only:
		--right_index;
		merged.push_back({right[right_index].distance, nullptr, &right[right_index]});
		break;
	    default:
		return {};
	}
    }
    std::reverse(merged.begin(), merged.end());
    std::stable_sort(merged.begin(), merged.end(), [](const merged_boundary &first,
		const merged_boundary &second) { return first.distance < second.distance; });
    return merged;
}

bool
same_boundary_events(const boundary_group &left, const boundary_group &right,
	double geometry_tolerance, double normal_tolerance, bool compare_normals,
	bool compare_sources)
{
    if (left.events.size() != right.events.size()) return false;
    std::vector<bool> used(right.events.size(), false);
    for (const boundary_event &left_event : left.events) {
	bool found = false;
	for (size_t i = 0; i < right.events.size(); ++i) {
	    const boundary_event &right_event = right.events[i];
	    if (used[i] || left_event.entering != right_event.entering ||
		!same_segment(*left_event.segment, *right_event.segment, geometry_tolerance)) continue;
	    if (left_event.segment->type == segment_type::primitive) {
		const int left_surface = left_event.entering ? left_event.segment->in_surfno : left_event.segment->out_surfno;
		const int right_surface = right_event.entering ? right_event.segment->in_surfno : right_event.segment->out_surfno;
		if (left_surface != right_surface) continue;
	    } else if (compare_sources) {
		const boundary_source &left_source = left_event.entering ?
		    left_event.segment->in_source : left_event.segment->out_source;
		const boundary_source &right_source = right_event.entering ?
		    right_event.segment->in_source : right_event.segment->out_source;
		if (!same_boundary_source(left_source, right_source, geometry_tolerance)) continue;
	    }
	    if (compare_normals && left_event.segment->geometry_valid && right_event.segment->geometry_valid) {
		const fastf_t *left_normal = left_event.entering ? left_event.segment->in_normal : left_event.segment->out_normal;
		const fastf_t *right_normal = right_event.entering ? right_event.segment->in_normal : right_event.segment->out_normal;
		if (!near_vector(left_normal, right_normal, normal_tolerance)) continue;
	    }
	    used[i] = true;
	    found = true;
	    break;
	}
	if (!found) return false;
    }
    return true;
}

std::string
boundary_labels(const boundary_group *group, bool compare_normals)
{
    if (!group) return "none";
    std::vector<std::string> labels;
    for (const boundary_event &event : group->events) {
	std::ostringstream label;
	label << (event.entering ? "enter " : "exit ") << segment_label(*event.segment);
	if (event.segment->type == segment_type::primitive) {
	    label << " surface=" << (event.entering ? event.segment->in_surfno : event.segment->out_surfno);
	} else {
	    const boundary_source &source = event.entering ?
		event.segment->in_source : event.segment->out_source;
	    if (source.present)
		label << " source=primitive " << source.name << " surface=" << source.surface;
	}
	if (compare_normals) {
	    if (event.segment->geometry_valid) {
		const fastf_t *normal = event.entering ? event.segment->in_normal : event.segment->out_normal;
		label << " normal=(" << std::setprecision(17) << normal[X] << ' '
		      << normal[Y] << ' ' << normal[Z] << ')';
	    } else {
		label << " normal=unavailable";
	    }
	}
	labels.push_back(label.str());
    }
    std::sort(labels.begin(), labels.end());
    std::ostringstream output;
    for (size_t i = 0; i < labels.size(); ++i) {
	if (i) output << ", ";
	output << labels[i];
    }
    return output.str();
}

bool
boundary_transforms_differ(const boundary_group &left, const boundary_group &right,
	double tolerance)
{
    for (const boundary_event &left_event : left.events) {
	const boundary_source &left_source = left_event.entering ?
	    left_event.segment->in_source : left_event.segment->out_source;
	const auto *left_transform = left_event.segment->type == segment_type::primitive ?
	    &left_event.segment->transform : (left_source.present ? &left_source.transform : nullptr);
	if (!left_transform) continue;
	bool identity_found = false;
	bool equal_transform_found = false;
	for (const boundary_event &right_event : right.events) {
	    if (left_event.entering != right_event.entering ||
		left_event.segment->type != right_event.segment->type ||
		left_event.segment->name != right_event.segment->name) continue;
	    const boundary_source &right_source = right_event.entering ?
		right_event.segment->in_source : right_event.segment->out_source;
	    if (left_event.segment->type == segment_type::partition &&
		(!right_source.present || left_source.name != right_source.name)) continue;
	    identity_found = true;
	    const auto &right_transform = left_event.segment->type == segment_type::primitive ?
		right_event.segment->transform : right_source.transform;
	    if (near_transform(*left_transform, right_transform, tolerance)) {
		equal_transform_found = true;
		break;
	    }
	}
	if (identity_found && !equal_transform_found) return true;
    }
    return false;
}

void
compare_layer(diff_result &result, const char *layer,
	const std::vector<shot_segment> &left_segments,
	const std::vector<shot_segment> &right_segments, double distance_tolerance,
	double normal_tolerance, bool compare_normals, bool compare_sources)
{
    const std::vector<boundary_group> left_boundaries = make_boundaries(left_segments);
    const std::vector<boundary_group> right_boundaries = make_boundaries(right_segments);
    const std::vector<merged_boundary> boundaries = merge_boundaries(left_boundaries, right_boundaries,
	distance_tolerance);

    for (const merged_boundary &boundary : boundaries) {
	if (boundary.left && boundary.right &&
	    same_boundary_events(*boundary.left, *boundary.right, distance_tolerance,
		normal_tolerance, compare_normals, compare_sources)) continue;
	result.different = true;
	std::ostringstream line;
	if (boundary.left && boundary.right) {
	    line << layer << " transition near " << distance_label(boundary.distance)
		 << ": left at " << distance_label(boundary.left->distance) << " {"
		 << boundary_labels(boundary.left, compare_normals) << "}, right at "
		 << distance_label(boundary.right->distance) << " {"
		 << boundary_labels(boundary.right, compare_normals) << '}';
	    if (boundary_transforms_differ(*boundary.left, *boundary.right, distance_tolerance))
		line << " (transform differs)";
	} else {
	    line << layer << " transition at " << distance_label(boundary.distance)
		 << ": left {" << boundary_labels(boundary.left, compare_normals)
		 << "}, right {" << boundary_labels(boundary.right, compare_normals) << '}';
	}
	result.lines.push_back(line.str());
    }

    struct interval_difference {
	double start;
	double end;
	std::string left;
	std::string right;
    };
    std::vector<interval_difference> intervals;
    for (size_t i = 1; i < boundaries.size(); ++i) {
	const double start = boundaries[i - 1].distance;
	const double end = boundaries[i].distance;
	if (!(end > start)) continue;
	const double midpoint = start + 0.5 * (end - start);
	const auto left_active = active_segments(left_segments, midpoint);
	const auto right_active = active_segments(right_segments, midpoint);
	if (same_active_set(left_active, right_active, distance_tolerance)) continue;
	const std::string left_label = active_labels(left_active);
	const std::string right_label = active_labels(right_active);
	if (!intervals.empty() && intervals.back().left == left_label &&
	    intervals.back().right == right_label && EQUAL(intervals.back().end, start)) {
	    intervals.back().end = end;
	} else {
	    intervals.push_back({start, end, left_label, right_label});
	}
    }
    for (const interval_difference &interval : intervals) {
	result.different = true;
	std::ostringstream line;
	line << layer << " interval [" << distance_label(interval.start) << ", "
	     << distance_label(interval.end) << "]: left {" << interval.left
	     << "}, right {" << interval.right << '}';
	result.lines.push_back(line.str());
    }
}

diff_result
compare_shots(const shot_record &left, const shot_record &right, double distance_tolerance,
	double normal_tolerance, bool compare_normals, bool compare_partitions,
	bool compare_primitives, bool compare_sources)
{
    diff_result result;
    if (!near_vector(left.origin, right.origin, distance_tolerance) ||
	!near_vector(left.direction, right.direction, distance_tolerance)) {
	result.different = true;
	result.lines.push_back("ray origin or direction differs");
    }
    if (compare_partitions)
	compare_layer(result, "partition", left.partitions, right.partitions,
		distance_tolerance, normal_tolerance, compare_normals, compare_sources);
    if (compare_primitives)
	compare_layer(result, "primitive", left.primitives, right.primitives,
		distance_tolerance, normal_tolerance, compare_normals, true);
    return result;
}

double
ray_parameter(const fastf_t *point, const fastf_t *origin, const fastf_t *direction)
{
    vect_t delta;
    VSUB2(delta, point, origin);
    const double denominator = VDOT(direction, direction);
    return ZERO(denominator) ? 0.0 : VDOT(delta, direction) / denominator;
}

} // namespace

struct nirt_core_diff_state {
    struct nirt_core_state *nss = nullptr;
    std::vector<shot_source> sources;
    std::vector<shot_pair> pairs;
    std::vector<nirt_core_seg> live_segments;
    size_t selected = 0;
    double distance_tolerance = BN_TOL_DIST;
    double normal_tolerance = BN_TOL_DIST;
    bool compare_normals = true;
    bool compare_partitions = true;
    bool compare_primitives = true;
    bool capturing_live = false;
};

namespace {

bool
read_pair(nirt_core_diff_state *state, size_t index, shot_record &left, shot_record &right,
	std::string &error)
{
    if (index >= state->pairs.size()) {
	error = "shot index is out of range";
	return false;
    }
    const shot_pair &pair = state->pairs[index];
    if (pair.left == NO_SHOT || pair.right == NO_SHOT) {
	error = "shot is absent from one input";
	return false;
    }
    return read_shot(state->sources[0], pair.left, left, error) &&
	read_shot(state->sources[1], pair.right, right, error);
}

bool
pair_records(nirt_core_diff_state *state, size_t index, shot_record &left, shot_record &right,
	std::string &error)
{
    if (state->sources.size() == 2) return read_pair(state, index, left, right, error);
    if (index >= state->pairs.size() || state->pairs[index].left == NO_SHOT) {
	error = "shot index is out of range";
	return false;
    }
    return read_shot(state->sources[0], state->pairs[index].left, left, error);
}

void
build_pairs(nirt_core_diff_state *state)
{
    state->pairs.clear();
    if (state->sources.empty()) return;
    const shot_source &left = state->sources[0];
    for (size_t i = 0; i < left.keys.size(); ++i) {
	shot_pair pair;
	pair.left = i;
	if (state->sources.size() == 2) {
	    const auto found = state->sources[1].positions.find(left.keys[i]);
	    if (found != state->sources[1].positions.end()) pair.right = found->second;
	}
	state->pairs.push_back(pair);
    }
    if (state->sources.size() != 2) return;
    const shot_source &right = state->sources[1];
    for (size_t i = 0; i < right.keys.size(); ++i) {
	if (left.positions.find(right.keys[i]) == left.positions.end())
	    state->pairs.push_back({NO_SHOT, i});
    }
}

shot_record
live_record(const nirt_core_diff_state *state, const shot_record &reference)
{
    shot_record shot;
    VMOVE(shot.origin, reference.origin);
    VMOVE(shot.direction, reference.direction);
    for (const nirt_core_seg &captured : state->live_segments) {
	if (captured.type != NIRT_PARTITION_SEG) continue;
	shot_segment segment;
	segment.name = captured.path_name;
	segment.in_dist = ray_parameter(captured.in, shot.origin, shot.direction);
	segment.out_dist = ray_parameter(captured.out, shot.origin, shot.direction);
	VMOVE(segment.in, captured.in);
	VMOVE(segment.out, captured.out);
	VMOVE(segment.in_normal, captured.nm_in);
	VMOVE(segment.out_normal, captured.nm_out);
	segment.in_surfno = captured.surf_num_in;
	segment.out_surfno = captured.surf_num_out;
	shot.partitions.push_back(std::move(segment));
    }
    return shot;
}

bool
replay_shot(nirt_core_diff_state *state, const shot_record &shot, std::string &error)
{
    struct nirt_core_state *nss = state->nss;
    if (!_nirt_core_get_rtip(nss)) {
	error = "no active geometry is available";
	return false;
    }
    if (nss->i->need_reprep && _nirt_core_raytrace_prep(nss)) {
	error = "raytrace preparation failed";
	return false;
    }
    nss->i->ap->a_rt_i = _nirt_core_get_rtip(nss);
    nss->i->ap->a_resource = _nirt_core_get_resource(nss);
    VMOVE(nss->i->vals->orig, shot.origin);
    VMOVE(nss->i->vals->dir, shot.direction);
    VMOVE(nss->i->ap->a_ray.r_pt, shot.origin);
    VMOVE(nss->i->ap->a_ray.r_dir, shot.direction);
    _nirt_core_targ2grid(nss);
    _nirt_core_dir2ae(nss);

    nirt_core_fmt_state saved_format = nss->i->fmt;
    nss->i->fmt.clear();
    state->live_segments.clear();
    state->capturing_live = true;
    _nirt_core_init_ovlp(nss);
    (void)rt_shootray(nss->i->ap);
    state->capturing_live = false;
    nss->i->fmt = std::move(saved_format);
    return true;
}

void
print_report(nirt_core_diff_state *state, size_t index, const diff_result &result)
{
    nirt_core_out(state->nss, "shot %zu: %s\n", index, result.different ? "different" : "equal");
    for (const std::string &line : result.lines) nirt_core_out(state->nss, "%s\n", line.c_str());
}

diff_result
evaluate_pair(nirt_core_diff_state *state, size_t index, std::string &error)
{
    diff_result result;
    if (index >= state->pairs.size()) {
	error = "shot index is out of range";
	return result;
    }
    const shot_pair &pair = state->pairs[index];
    if (pair.left == NO_SHOT || (state->sources.size() == 2 && pair.right == NO_SHOT)) {
	result.different = true;
	result.lines.push_back(pair.left == NO_SHOT ? "shot is absent from left input" :
		"shot is absent from right input");
	return result;
    }

    shot_record left;
    shot_record right;
    if (!pair_records(state, index, left, right, error)) return result;
    bool compare_primitives = state->compare_primitives;
    if (state->sources.size() == 1) {
	if (!replay_shot(state, left, error)) return result;
	right = live_record(state, left);
	compare_primitives = false;
    }
    return compare_shots(left, right, state->distance_tolerance, state->normal_tolerance,
	state->compare_normals, state->compare_partitions, compare_primitives,
	state->sources.size() == 2);
}

int
diff_cmd_load(void *context, int argc, const char *argv[])
{
    nirt_core_diff_state *state = static_cast<nirt_core_diff_state *>(context);
    if (argc < 2 || argc > 3) {
	nirt_core_err(state->nss, "Usage: diff load file [file2]\n");
	return -1;
    }
    std::vector<shot_source> sources(static_cast<size_t>(argc - 1));
    std::string error;
    for (int i = 1; i < argc; ++i) {
	const std::string filename = _nirt_core_decode_filename(argv[i]);
	if (!index_source(sources[static_cast<size_t>(i - 1)], filename.c_str(), error)) {
	    nirt_core_err(state->nss, "diff load: %s\n", error.c_str());
	    return -1;
	}
    }
    if (sources.size() == 2 && sources[0].has_primitives != sources[1].has_primitives) {
	nirt_core_err(state->nss, "diff load: inputs use incompatible primitive capture formats\n");
	return -1;
    }
    state->sources = std::move(sources);
    build_pairs(state);
    state->selected = 0;
    nirt_core_out(state->nss, "loaded %zu shot%s from %zu file%s\n", state->pairs.size(),
	state->pairs.size() == 1 ? "" : "s", state->sources.size(),
	state->sources.size() == 1 ? "" : "s");
    return 0;
}

int
diff_cmd_clear(void *context, int argc, const char **UNUSED(argv))
{
    nirt_core_diff_state *state = static_cast<nirt_core_diff_state *>(context);
    if (argc != 1) {
	nirt_core_err(state->nss, "Usage: diff clear\n");
	return -1;
    }
    state->sources.clear();
    state->pairs.clear();
    state->live_segments.clear();
    state->selected = 0;
    return 0;
}

bool
parse_index(const char *text, size_t &index)
{
    try {
	size_t consumed = 0;
	const unsigned long long value = std::stoull(text, &consumed);
	if (consumed != std::string(text).size()) return false;
	index = static_cast<size_t>(value);
	return static_cast<unsigned long long>(index) == value;
    } catch (const std::exception &) {
	return false;
    }
}

int
diff_cmd_select(void *context, int argc, const char *argv[])
{
    nirt_core_diff_state *state = static_cast<nirt_core_diff_state *>(context);
    size_t index = 0;
    if (argc != 2 || !parse_index(argv[1], index) || index >= state->pairs.size()) {
	nirt_core_err(state->nss, "Usage: diff select index\n");
	return -1;
    }
    state->selected = index;
    nirt_core_out(state->nss, "selected shot %zu\n", index);
    return 0;
}

int
diff_cmd_step(void *context, int argc, const char **UNUSED(argv), bool forward)
{
    nirt_core_diff_state *state = static_cast<nirt_core_diff_state *>(context);
    if (argc != 1 || state->pairs.empty()) {
	nirt_core_err(state->nss, "diff: no loaded shots\n");
	return -1;
    }
    if (forward) {
	if (state->selected + 1 >= state->pairs.size()) {
	    nirt_core_err(state->nss, "diff: already at the last shot\n");
	    return -1;
	}
	++state->selected;
    } else {
	if (state->selected == 0) {
	    nirt_core_err(state->nss, "diff: already at the first shot\n");
	    return -1;
	}
	--state->selected;
    }
    nirt_core_out(state->nss, "selected shot %zu\n", state->selected);
    return 0;
}

int diff_cmd_next(void *context, int argc, const char *argv[])
{
    return diff_cmd_step(context, argc, argv, true);
}

int diff_cmd_previous(void *context, int argc, const char *argv[])
{
    return diff_cmd_step(context, argc, argv, false);
}

int
diff_cmd_replay(void *context, int argc, const char **UNUSED(argv))
{
    nirt_core_diff_state *state = static_cast<nirt_core_diff_state *>(context);
    if (argc != 1 || state->sources.empty() || state->selected >= state->pairs.size()) {
	nirt_core_err(state->nss, "Usage: diff replay\n");
	return -1;
    }
    const shot_pair &pair = state->pairs[state->selected];
    const size_t source_index = pair.left != NO_SHOT ? 0 : 1;
    const size_t shot_index = pair.left != NO_SHOT ? pair.left : pair.right;
    shot_record shot;
    std::string error;
    if (!read_shot(state->sources[source_index], shot_index, shot, error) ||
	!replay_shot(state, shot, error)) {
	nirt_core_err(state->nss, "diff replay: %s\n", error.c_str());
	return -1;
    }
    nirt_core_out(state->nss, "replayed shot %zu\n", state->selected);
    return 0;
}

int
diff_cmd_report(void *context, int argc, const char *argv[])
{
    nirt_core_diff_state *state = static_cast<nirt_core_diff_state *>(context);
    if (state->pairs.empty()) {
	nirt_core_err(state->nss, "diff report: no loaded shots\n");
	return -1;
    }
    size_t index = state->selected;
    if (argc > 2 || (argc == 2 && !parse_index(argv[1], index)) || index >= state->pairs.size()) {
	nirt_core_err(state->nss, "Usage: diff report [index]\n");
	return -1;
    }
    std::string error;
    const diff_result result = evaluate_pair(state, index, error);
    if (!error.empty()) {
	nirt_core_err(state->nss, "diff report: %s\n", error.c_str());
	return -1;
    }
    state->selected = index;
    print_report(state, index, result);
    return 0;
}

std::string
index_ranges(const std::vector<size_t> &indices)
{
    if (indices.empty()) return "none";
    std::ostringstream output;
    for (size_t begin = 0; begin < indices.size();) {
	size_t end = begin;
	while (end + 1 < indices.size() && indices[end + 1] == indices[end] + 1)
	    ++end;
	if (begin) output << ", ";
	output << indices[begin];
	if (end != begin) output << '-' << indices[end];
	begin = end + 1;
    }
    return output.str();
}

int
diff_cmd_list(void *context, int argc, const char *argv[])
{
    nirt_core_diff_state *state = static_cast<nirt_core_diff_state *>(context);
    bool different_only = state->sources.size() == 2;
    size_t limit = std::numeric_limits<size_t>::max();
    int argument = 1;
    if (argument < argc && (BU_STR_EQUAL(argv[argument], "all") ||
	BU_STR_EQUAL(argv[argument], "different"))) {
	different_only = BU_STR_EQUAL(argv[argument], "different");
	++argument;
    }
    if (argument < argc && !parse_index(argv[argument++], limit)) {
	nirt_core_err(state->nss, "Usage: diff list [all|different] [limit]\n");
	return -1;
    }
    if (argument != argc || state->sources.empty()) {
	nirt_core_err(state->nss, "Usage: diff list [all|different] [limit]\n");
	return -1;
    }
    std::vector<size_t> listed_indices;
    for (size_t i = 0; i < state->pairs.size() && listed_indices.size() < limit; ++i) {
	if (different_only) {
	    std::string error;
	    const diff_result result = evaluate_pair(state, i, error);
	    if (!error.empty()) {
		nirt_core_err(state->nss, "diff list: %s\n", error.c_str());
		return -1;
	    }
	    if (!result.different) continue;
	    listed_indices.push_back(i);
	    continue;
	}
	const shot_pair &pair = state->pairs[i];
	const size_t source_index = pair.left != NO_SHOT ? 0 : 1;
	const size_t shot_index = pair.left != NO_SHOT ? pair.left : pair.right;
	shot_record shot;
	std::string error;
	if (!read_shot(state->sources[source_index], shot_index, shot, error)) {
	    nirt_core_err(state->nss, "diff list: %s\n", error.c_str());
	    return -1;
	}
	nirt_core_out(state->nss, "%c%zu origin=(%.17g %.17g %.17g) direction=(%.17g %.17g %.17g)%s\n",
	    i == state->selected ? '*' : ' ', i, V3ARGS(shot.origin), V3ARGS(shot.direction),
	    pair.left == NO_SHOT ? " [right only]" :
	    (state->sources.size() == 2 && pair.right == NO_SHOT ? " [left only]" : ""));
	listed_indices.push_back(i);
    }
    if (different_only)
	nirt_core_out(state->nss, "different shots: %s\n", index_ranges(listed_indices).c_str());
    nirt_core_out(state->nss, "%zu shot%s listed\n", listed_indices.size(),
	listed_indices.size() == 1 ? "" : "s");
    return 0;
}

bool
parse_switch(const char *text, bool &value)
{
    if (BU_STR_EQUAL(text, "1") || BU_STR_EQUAL(text, "on") || BU_STR_EQUAL(text, "true")) {
	value = true;
	return true;
    }
    if (BU_STR_EQUAL(text, "0") || BU_STR_EQUAL(text, "off") || BU_STR_EQUAL(text, "false")) {
	value = false;
	return true;
    }
    return false;
}

int
diff_cmd_settings(void *context, int argc, const char *argv[])
{
    nirt_core_diff_state *state = static_cast<nirt_core_diff_state *>(context);
    if (argc == 1) {
	nirt_core_out(state->nss, "distance_tolerance %.17g\nnormal_tolerance %.17g\n",
	    state->distance_tolerance, state->normal_tolerance);
	nirt_core_out(state->nss, "normals %s\npartitions %s\nprimitives %s\n",
	    state->compare_normals ? "on" : "off", state->compare_partitions ? "on" : "off",
	    state->compare_primitives ? "on" : "off");
	return 0;
    }
    if (argc > 3) {
	nirt_core_err(state->nss, "Usage: diff settings [key [value]]\n");
	return -1;
    }
    const std::string key(argv[1]);
    if (argc == 2) {
	if (key == "distance_tolerance") nirt_core_out(state->nss, "%.17g\n", state->distance_tolerance);
	else if (key == "normal_tolerance") nirt_core_out(state->nss, "%.17g\n", state->normal_tolerance);
	else if (key == "normals") nirt_core_out(state->nss, "%s\n", state->compare_normals ? "on" : "off");
	else if (key == "partitions") nirt_core_out(state->nss, "%s\n", state->compare_partitions ? "on" : "off");
	else if (key == "primitives") nirt_core_out(state->nss, "%s\n", state->compare_primitives ? "on" : "off");
	else {
	    nirt_core_err(state->nss, "diff settings: unknown key %s\n", key.c_str());
	    return -1;
	}
	return 0;
    }
    try {
	if (key == "distance_tolerance" || key == "normal_tolerance") {
	    size_t consumed = 0;
	    const double value = std::stod(argv[2], &consumed);
	    if (consumed != std::string(argv[2]).size() || value < 0.0 || !std::isfinite(value))
		throw std::invalid_argument("invalid tolerance");
	    (key == "distance_tolerance" ? state->distance_tolerance : state->normal_tolerance) = value;
	} else {
	    bool *setting = key == "normals" ? &state->compare_normals :
		(key == "partitions" ? &state->compare_partitions :
		(key == "primitives" ? &state->compare_primitives : nullptr));
	    if (!setting || !parse_switch(argv[2], *setting)) throw std::invalid_argument("invalid setting");
	}
    } catch (const std::exception &) {
	nirt_core_err(state->nss, "diff settings: invalid value for %s\n", key.c_str());
	return -1;
    }
    return 0;
}

const struct bu_cmdtab diff_commands[] = {
    {"clear", diff_cmd_clear},
    {"list", diff_cmd_list},
    {"load", diff_cmd_load},
    {"next", diff_cmd_next},
    {"previous", diff_cmd_previous},
    {"replay", diff_cmd_replay},
    {"report", diff_cmd_report},
    {"select", diff_cmd_select},
    {"settings", diff_cmd_settings},
    {nullptr, nullptr}
};

void
diff_usage(struct nirt_core_state *nss)
{
    nirt_core_out(nss,
	"Usage: diff load file [file2]\n"
	"       diff list [all|different] [limit]\n"
	"       diff select index | next | previous\n"
	"       diff replay | report [index]\n"
	"       diff settings [key [value]]\n"
	"       diff clear\n"
	"One input file compares recorded partitions with the active geometry;\n"
	"two input files compare recorded results directly.  list different may\n"
	"raytrace many records in one-file mode.  replay shoots the selected ray.\n"
	"Primitive segments and partition contributors require two-file comparison.\n"
	"Settings: distance_tolerance, normal_tolerance, normals, partitions, primitives.\n");
}

} // namespace

void
_nirt_core_diff_create(struct nirt_core_state *nss)
{
    if (!nss || !nss->i) return;
    nss->i->diff_state = new nirt_core_diff_state;
    nss->i->diff_state->nss = nss;
}

void
_nirt_core_diff_destroy(struct nirt_core_state *nss)
{
    if (!nss || !nss->i) return;
    delete nss->i->diff_state;
    nss->i->diff_state = nullptr;
}

void
_nirt_core_diff_add_seg(struct nirt_core_state *nss, nirt_core_seg *segment)
{
    if (!nss || !nss->i || !nss->i->diff_state || !segment ||
	!nss->i->diff_state->capturing_live) return;
    nss->i->diff_state->live_segments.push_back(*segment);
}

extern "C" int
_nirt_core_cmd_diff(void *context, int argc, const char *argv[])
{
    struct nirt_core_state *nss = static_cast<struct nirt_core_state *>(context);
    if (!nss || !nss->i || !nss->i->diff_state) return -1;
    if (argc == 1) {
	diff_usage(nss);
	return 0;
    }
    int result = 0;
    if (bu_cmd(diff_commands, argc - 1, argv + 1, 0, nss->i->diff_state, &result) != BRLCAD_OK) {
	nirt_core_err(nss, "diff: unknown subcommand %s\n", argv[1]);
	diff_usage(nss);
	return -1;
    }
    return result;
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
