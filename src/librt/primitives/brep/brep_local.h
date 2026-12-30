/*                    B R E P _ L O C A L . H
 * BRL-CAD
 *
 * Copyright (c) 2013-2026 United States Government as represented by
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
/** @file brep_local.h
 *
 * Local data structures for brep primitive
 */

#ifndef LIBRT_PRIMITIVES_BREP_BREP_LOCAL_H
#define LIBRT_PRIMITIVES_BREP_BREP_LOCAL_H

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>


// Every interval operation rounds both endpoints outward. On IEEE binary64
// the encodings of adjacent finite values differ by one, in reverse order
// for negative values. Preserve nextafter's handling of signed zero and
// nonfinite inputs. Only the returned value is used, not floating exceptions.
inline double
brep_interval_step(double value, bool upward)
{
    if constexpr (sizeof(double) == sizeof(uint64_t) &&
	    std::numeric_limits<double>::is_iec559 &&
	    std::numeric_limits<double>::digits == 53) {
	constexpr uint64_t sign = uint64_t{1} << 63;
	// Integer and floating-point words can have different byte orders.
	const double negative_zero = -0.0;
	uint64_t sign_encoding, bits;
	std::memcpy(&sign_encoding, &negative_zero, sizeof(sign_encoding));
	std::memcpy(&bits, &value, sizeof(bits));
	if (sign_encoding == sign && (bits & ~sign) && std::isfinite(value)) {
	    if (upward != ((bits & sign) != 0))
		++bits;
	    else
		--bits;
	    std::memcpy(&value, &bits, sizeof(value));
	    return value;
	}
    }
    return std::nextafter(value, upward ? INFINITY : -INFINITY);
}


// Keep even sub-tolerance chords around their original midpoints.
template <typename Hits>
inline bool
brep_preserves_pair(const Hits &prior, size_t old, const Hits &retry, size_t i,
    double tolerance)
{
    const double in = prior[old].dist;
    const double out = prior[old + 1].dist;
    const double middle = in + (out - in) * 0.5;
    return retry[i].dist < middle && middle < retry[i + 1].dist &&
	std::fabs(in - retry[i].dist) <= tolerance &&
	std::fabs(out - retry[i + 1].dist) <= tolerance;
}


// Both replay endpoints must agree with the independent support
// enclosures and the surviving crossing must keep its direction.
template <typename Hit, typename Hits, typename Interval>
inline bool
brep_singleton_matches(const Hit &survivor, const Hits &retry,
    const Interval bounds[2], double tolerance)
{
    if (retry.size() != 2 || !(retry[0].dist < retry[1].dist) ||
	    !(bounds[0].maximum < bounds[1].minimum) ||
	    !std::isfinite(tolerance) || tolerance < 0.0)
	return false;
    for (size_t i = 0; i < 2; ++i) {
	if (retry[i].face != survivor.face ||
		!(std::fabs(retry[i].dist - bounds[i].minimum) <= tolerance) ||
		!(std::fabs(retry[i].dist - bounds[i].maximum) <= tolerance))
	    return false;
    }
    const auto &match = retry[0].direction == survivor.direction ? retry[0] : retry[1];
    return match.direction == survivor.direction &&
	std::fabs(match.dist - survivor.dist) <= tolerance;
}


// Accept a single additional interval only when it restores the specific
// discarded crossing. Never splice the witness into the replayed hits.
template <typename Hits, typename Hit>
inline bool
brep_unmatched_pair_matches(const Hits &prior, const Hits &retry,
    const Hit &lost, double tolerance, size_t *added = nullptr)
{
    if (!prior.size() || prior.size() % 2 || retry.size() != prior.size() + 2 ||
	    !std::isfinite(tolerance) || tolerance < 0.0)
	return false;
    size_t old = 0;
    bool restored = false;
    for (size_t i = 0; i < retry.size(); i += 2) {
	const auto &in = retry[i];
	const auto &out = retry[i + 1];
	if (!std::isfinite(in.dist) || !std::isfinite(out.dist) ||
		!(in.dist < out.dist) || (i && !(retry[i - 1].dist < in.dist)))
	    return false;
	if (old < prior.size() && brep_preserves_pair(prior, old, retry, i, tolerance)) {
	    old += 2;
	    continue;
	}
	const auto &match = in.direction == lost.direction ? in : out;
	if (restored || match.face != lost.face || match.direction != lost.direction ||
		!(std::fabs(match.dist - lost.dist) <= tolerance))
	    return false;
	if (added)
	    *added = i;
	restored = true;
    }
    return restored && old == prior.size();
}


template <typename Hit, typename Root>
inline bool
brep_matches_bound(const Hit &hit, const Root &root, double tolerance)
{
    return hit.face == root.face && hit.direction == root.direction &&
	std::fabs(hit.dist - root.bound.minimum) <= tolerance &&
	std::fabs(hit.dist - root.bound.maximum) <= tolerance;
}


// A corrected point on a split is only a hint. Prove uniqueness over
// the enclosing rectangle, including any extra area from clipping.
// Require the root in the common transverse strip so no extra area
// can supply the existence proof. Never bridge even a one-ulp gap.
template <typename Box, typename Enclosure>
inline bool
brep_adjacent_box_hull(Box &box, const Box &other, const Enclosure &tight)
{
    for (int d = 0; d < 2; ++d) {
	if (!std::equal_to<double>{}(box.maximum[d], other.minimum[d]))
	    continue;
	const int cross = 1 - d;
	if (!(std::max(box.minimum[cross], other.minimum[cross]) < tight.minimum[cross] &&
		tight.maximum[cross] < std::min(box.maximum[cross], other.maximum[cross])))
	    return false;
	box.maximum[d] = other.maximum[d];
	box.minimum[cross] = std::min(box.minimum[cross], other.minimum[cross]);
	box.maximum[cross] = std::max(box.maximum[cross], other.maximum[cross]);
	return true;
    }
    return false;
}


// Reject incomplete streams before requesting an expensive prepared
// solve. Keep possible crack pairs untouched. A separation greater
// than two matching radii also prevents two removals using one root.
template <typename Hits, typename Direction>
inline bool
brep_exterior_candidate(const Hits &raw, Direction entering, double tolerance)
{
    bool expect_entry = true;
    for (size_t i = 0; i < raw.size(); ++i) {
	const auto &hit = raw[i];
	if (i && (hit.trimmed || raw[i - 1].trimmed) &&
		!(hit.dist - raw[i - 1].dist > 2.0 * tolerance))
	    return false;
	if (hit.trimmed)
	    continue;
	if ((hit.direction == entering) != expect_entry)
	    return false;
	expect_entry = !expect_entry;
    }
    return expect_entry;
}


// Both observations must identify the same exterior root uniquely.
template <typename Hit, typename Roots>
inline bool
brep_exterior_match(const Hit &forward, const Hit &reverse, const Roots &roots, double tolerance)
{
    bool found = false;
    for (const auto &root : roots) {
	const bool first = brep_matches_bound(forward, root, tolerance);
	const bool second = brep_matches_bound(reverse, root, tolerance);
	if (first != second || (first && found))
	    return false;
	found |= first;
    }
    return found;
}


// A close replay can still slide a thin gap past its original midpoint.
// Check both the ordered support bounds and the material on either side.
template <typename Hits, typename Roots>
inline bool
brep_matches_stream(const Hits &retry, const Roots &roots, double tolerance)
{
    if (roots.size() != retry.size())
	return false;
    for (size_t i = 0; i < retry.size(); ++i) {
	const auto &root = roots[i];
	const auto &hit = retry[i];
	if (!brep_matches_bound(hit, root, tolerance))
	    return false;
	if (i) {
	    const double left = roots[i - 1].bound.maximum;
	    const double right = root.bound.minimum;
	    const double middle = left + (right - left) * 0.5;
	    if (!(left < right && retry[i - 1].dist < middle && middle < hit.dist))
		return false;
	}
    }
    return true;
}


// One void separates two material intervals.
constexpr size_t BREP_VOID_CROSSINGS = 4;


// The original chord may span a void or be one of two intervals.
// Retain both observations exactly. Reject ambiguous assignments even
// when two shallow crossings are closer than the matching tolerance.
template <typename Hits, typename Roots>
inline bool
brep_retain_void_hits(const Hits &prior, Hits &result, const Roots &roots, double tolerance)
{
    if (prior.size() != 2 || roots.size() != BREP_VOID_CROSSINGS || result.size() != roots.size())
	return false;
    size_t next = 0;
    for (size_t i = 0; i < prior.size(); ++i) {
	size_t match = roots.size();
	for (size_t j = 0; j < roots.size(); ++j) {
	    if (!brep_matches_bound(prior[i], roots[j], tolerance))
		continue;
	    if (j < next || match != roots.size())
		return false;
	    match = j;
	}
	if (match == roots.size())
	    return false;
	result[match] = prior[i];
	next = match + 1;
    }
    return brep_matches_stream(result, roots, tolerance);
}


template <typename Root>
inline bool
brep_opposite_root(const Root &root, const Root &other)
{
    return other.face == root.face && other.direction != root.direction &&
	other.bound.minimum <= -root.bound.minimum && other.bound.maximum >= -root.bound.maximum;
}


// The exterior and interior inventories are disjoint. A raw
// observation must have exactly one owner, used only once.
template <typename Hits, typename Roots>
inline bool
brep_distinct_root_matches(const Hits &raw, const Roots &inside, const Roots &outside, double tolerance)
{
    std::vector<const typename Roots::value_type *> used;
    for (const auto &hit : raw) {
	const typename Roots::value_type *matched = nullptr;
	for (const auto &root : hit.trimmed ? outside : inside) {
	    if (!brep_matches_bound(hit, root, tolerance))
		continue;
	    if (matched)
		return false;
	    matched = &root;
	}
	if (!matched || std::find(used.begin(), used.end(), matched) != used.end())
	    return false;
	used.push_back(matched);
    }
    return true;
}


// Consume the reverse proof only after aligning the signed intervals.
// A matching point estimate cannot bridge disjoint enclosures.
template <typename Hits, typename Roots>
inline bool
brep_reverse_stream_matches(const Hits &result, const Roots &forward, Roots &reverse, double tolerance)
{
    if (forward.empty() || reverse.size() != forward.size())
	return false;
    std::reverse(reverse.begin(), reverse.end());
    for (size_t i = 0; i < forward.size(); ++i) {
	auto &other = reverse[i];
	const auto &root = forward[i];
	if (!brep_opposite_root(root, other))
	    return false;
	other.bound = {-other.bound.maximum, -other.bound.minimum};
	other.direction = root.direction;
    }
    return brep_matches_stream(result, reverse, tolerance);
}


template <typename Hits, typename Hit, typename Roots>
inline bool
brep_near_pair_matches(const Hits &prior, const Hits &retry, const Hit &lost,
    const Roots &roots, double tolerance, size_t &added)
{
    if (!brep_unmatched_pair_matches(prior, retry, lost, tolerance, &added) ||
	    !brep_matches_stream(retry, roots, tolerance))
	return false;
    // Never rely on a roundoff-sized join to add material.
    if (roots[added].joined || roots[added + 1].joined ||
	    (added && !(prior[added - 1].dist < retry[added].dist)) ||
	    (added < prior.size() && !(retry[added + 1].dist < prior[added].dist)))
	return false;

    const auto retained = [added](size_t i) { return i < added ? i : i + 2; };
    for (size_t i = 0; i < prior.size(); ++i) {
	const auto &hit = retry[retained(i)];
	if (prior[i].face != hit.face || prior[i].direction != hit.direction)
	    return false;
	if (i && !(i % 2)) {
	    const double end = prior[i - 1].dist;
	    const double middle = end + (prior[i].dist - end) * 0.5;
	    if (!(retry[retained(i - 1)].dist < middle && middle < hit.dist) ||
		    (i == added && !(retry[added + 1].dist < middle ||
			middle < retry[added].dist)))
		return false;
	}
    }
    return true;
}


// The prepared pass stopped short of proof. Match its sorted observations
// to distinct boundaries. At most one endpoint (the mate of an odd last
// observation) may lack evidence. No extra unobserved pair is justified.
template <typename Hits>
inline bool
brep_recovery_matches(const Hits &prior, const Hits &retry,
    const double *events, size_t count, double tolerance)
{
    if (count <= prior.size() || prior.size() % 2 ||
	    retry.size() != count + count % 2 || !std::isfinite(tolerance) ||
	    tolerance < 0.0)
	return false;
    size_t old = 0;
    size_t observed = 0;
    for (size_t i = 0; i < retry.size(); ++i) {
	const double t = retry[i].dist;
	if (!std::isfinite(t) || (i && !(retry[i - 1].dist < t)))
	    return false;
	if (observed < count && std::fabs(events[observed] - t) <= tolerance)
	    ++observed;

	if (i % 2 && old < prior.size() &&
		brep_preserves_pair(prior, old, retry, i - 1, tolerance))
	    old += 2;
    }
    return old == prior.size() && observed == count;
}


struct brep_directional_object_shared_cache;


struct brep_edge_span {
    ON_BezierCurve curve;
    ON_BoundingBox bbox;
    ON_Interval edge_domain;
    int edge_index = -1;
};


struct brep_trim_span {
    ON_BezierCurve curve;
    ON_Interval trim_domain;
};


struct brep_edge_trim_cell {
    ON_Interval edge_domain;
    ON_Interval trim_domain;
    size_t edge_span = 0;
    size_t trim_span_begin = 0;
    size_t trim_span_count = 0;
    int trim_index = -1;
};


struct brep_sector_geometry;

// Cached by the diagnostic replay only. A span needs complete,
// oppositely oriented frames on both incident trims.
struct brep_frame_study {
    int edge_index = -1;
    double conversion_bound = 0.0;
    std::vector<bool> paired;
    std::shared_ptr<const brep_sector_geometry> geometry;
    size_t crossed_cells = 0;
    size_t surface_pieces = 0;
    size_t regular_cells = 0;
    size_t unsupported_cells = 0;
    size_t ambiguous_cells = 0;
    bool exhausted = false;
};


struct brep_sector_study {
    size_t cells = 0;
    size_t candidates = 0;
    size_t frame_pairs = 0;
    double distance_lower = 0.0;
    double distance_upper = 0.0;
    double ray_min = 0.0;
    double ray_max = 0.0;
    int turn = 0;       // Positive for convex, negative for reentrant.
    int state = 0;      // Positive inside, negative outside.
    int crossing = 0;   // Positive for an exit, negative for an entry.
};


extern "C" RT_EXPORT const char *_rt_brep_sector_test(const struct soltab *stp,
    const fastf_t origin[3], const fastf_t direction[3], const brep_frame_study *frames,
    size_t limit, brep_sector_study *result);


extern "C" RT_EXPORT bool _rt_brep_edge_root_bounds_test(const struct soltab *stp,
    const fastf_t origin[3], const fastf_t direction[3],
    struct rt_brep_trace_surface_box *box, struct rt_brep_trace_local_root *root);


// Test-only witnesses. No event or box in the shot trace is changed.
struct brep_shared_crossing {
    double t_min;
    double t_max;
    int direction;
    bool seam;
};

struct brep_shared_study {
    std::vector<brep_shared_crossing> crossings;
};

extern "C" RT_EXPORT const char *_rt_brep_shared_boundary_test(const struct soltab *stp,
    const fastf_t origin[3], const fastf_t direction[3], const struct bn_tol *tol,
    const struct rt_brep_shot_trace *trace, brep_shared_study *result);


// Numerical observations only. Keep these separate from certified events.
struct brep_boundary_census {
    size_t knots = 0;
    size_t seams = 0;
    size_t ambiguous_roots = 0;
    size_t other_roots = 0;
};

extern "C" RT_EXPORT brep_boundary_census _rt_brep_boundary_census(
    const struct soltab *stp, const struct rt_brep_shot_trace *trace);


extern "C" RT_EXPORT const char *_rt_brep_trim_point_test(
    const ON_BrepFace *face, const double uv[2], double *gap);


extern "C" RT_EXPORT bool brep_trim_hull_excludes(
    const ON_BrepFace &face, const ON_Interval cell[2], size_t &remaining,
    ON_BoundingBox &hull);


extern "C" RT_EXPORT bool brep_arc_enclosure(
    const ON_Interval &domain, const ON_Interval &angle, size_t count,
    size_t index, const ON_Interval &local, ON_Interval &result);


struct brep_trim_cell_study {
    const char *chart = "unsupported";
    const char *status = "unavailable";
    ON_Interval nurbs[2] = {ON_Interval::EmptyInterval, ON_Interval::EmptyInterval};
    ON_Interval trim[2] = {ON_Interval::EmptyInterval, ON_Interval::EmptyInterval};
    double gap = 0.0;
    size_t visited = 0;
};


extern "C" RT_EXPORT brep_trim_cell_study _rt_brep_trim_cell_test(
    const struct brep_specific *bs, const fastf_t origin[3], const fastf_t direction[3],
    const struct rt_brep_trace_local_root *root);


struct brep_closure_study {
    const char *status = "unavailable";
    double width = 0.0;
    double seam_min = 0.0;
    double seam_max = 0.0;
    double bevel_min = 0.0;
    double bevel_max = 0.0;
    double radius = 0.0;
};


struct brep_material_study {
    brep_closure_study closure;
    size_t cells = 0;
    int turn = 0;
    int state = 0;
    int proposal = -1;
    double midpoint_margin = 0.0;
    double lift_margin = 0.0;
    double interior_margin = 0.0;
};


extern "C" RT_EXPORT const char *_rt_brep_material_test(const struct soltab *stp,
    const fastf_t direction[3], int edge_index, int crossing,
    const struct rt_brep_trace_surface_box *boxes, size_t limit, brep_material_study *result,
    const brep_sector_study *sector = nullptr);


struct brep_edge_record {
    ON_BoundingBox bbox;
    double bbox_coordinate_scale = 0.0;
    size_t span_begin = 0;
    size_t span_count = 0;
    double tolerance = ON_UNSET_VALUE;
    double model_tolerance = 0.0;
    double declared_tolerance = ON_UNSET_VALUE;
    double measured_discrepancy = ON_UNSET_VALUE;
    double discrepancy_lower_bound = ON_UNSET_VALUE;
    double discrepancy_upper_bound = ON_UNSET_VALUE;
    double discrepancy_bound_tolerance = ON_UNSET_VALUE;
    size_t correspondence_cells = 0;
    size_t correspondence_depth = 0;
    size_t discrepancy_bound_cells = 0;
    size_t discrepancy_bound_depth = 0;
    size_t trim_cell_begin[2] = {0, 0};
    size_t trim_cell_count[2] = {0, 0};
    int edge_index = -1;
    int face_index[2] = {-1, -1};
    bool supported = false;
    bool bbox_coordinate_scale_valid = false;
    bool discrepancy_measured = false;
    bool correspondence_screened = false;
    bool correspondence_supported = false;
    bool correspondence_exhausted = false;
    bool discrepancy_bounded = false;
    bool discrepancy_bound_exhausted = false;
    bool discrepancy_endpoints_certified = false;
    bool frame_interval_supported = false;
    bool discrepancy_sample_authorized = false;
    int discrepancy_proof_class = 0;
    bool discrepancy_authorized = false;
    bool tolerance_inferred = false;
};


struct brep_surface_control_layout {
    const double *packed_controls = NULL;
    size_t packed_begin = 0;
    size_t packed_count = 0;
    int stride[2] = {0, 0};
    int order[2] = {0, 0};
    bool packed = false;
    bool direct = false;
    bool rational = false;
};


struct brep_surface_span {
    ON_BezierSurface surface;
    brep_surface_control_layout control_layout;
    ON_BoundingBox bbox;
    double bbox_coordinate_scale = 0.0;
    /* Conservative, unnormalized Su x Sv component hull over the complete
     * Bezier span.  It is geometry-only prep data: a ray direction turns it
     * into a cheap transversality proof without rebuilding derivatives. */
    double normal_hull_minimum[3] = {0.0, 0.0, 0.0};
    double normal_hull_maximum[3] = {0.0, 0.0, 0.0};
    double normal_hull_magnitude_upper = 0.0;
    ON_Interval surface_domain[2];
    int face_index = -1;
    int span_index = -1;
    unsigned int singular_side_mask = 0;
    unsigned int routing_capability_flags = 0;
    unsigned int routing_risk_flags = 0;
    bool control_points_valid = false;
    bool bbox_coordinate_scale_valid = false;
    bool normal_hull_valid = false;
    bool routing_correction_cell_overlap = false;
};


struct brep_routing_feature_cell {
    ON_BoundingBox bbox;
    ON_Interval surface_domain[2];
    uint32_t span_index_begin = 0;
    uint32_t span_index_count = 0;
    uint32_t directional_span_begin = 0;
    uint32_t directional_span_count = 0;
    unsigned int capability_flags = 0;
    unsigned int risk_flags = 0;
    uint32_t leaf_ordinal = UINT32_MAX;
    int face_index = -1;
};


struct brep_routing_control_interval {
    double minimum[4] = {0.0, 0.0, 0.0, 0.0};
    double maximum[4] = {0.0, 0.0, 0.0, 0.0};
};


struct brep_routing_subpatch_bbox {
    ON_BoundingBox bbox;
    double normal_hull_minimum[3] = {0.0, 0.0, 0.0};
    double normal_hull_maximum[3] = {0.0, 0.0, 0.0};
    double normal_hull_magnitude_upper = 0.0;
    bool normal_hull_valid = false;
};


/* Immutable association between one untrimmed SurfaceTree feature cell and
 * one prepared Bezier span.  The normalized box and its geometry-only normal
 * hull are rebuilt after either fresh or cached SurfaceTree prep. */
struct brep_directional_cell_span {
    double normalized_minimum[2] = {0.0, 0.0};
    double normalized_maximum[2] = {1.0, 1.0};
    double normal_hull_minimum[3] = {0.0, 0.0, 0.0};
    double normal_hull_maximum[3] = {0.0, 0.0, 0.0};
    double normal_hull_magnitude_upper = 0.0;
    uint32_t span_index = UINT32_MAX;
    uint32_t subpatch_begin = 0;
    uint16_t subpatch_count = 0;
    bool normal_hull_valid = false;
    bool cell_domain_mapped = false;
};


struct brep_directional_subpatch {
    ON_BoundingBox bbox;
    double bbox_coordinate_scale = 0.0;
    double normalized_minimum[2] = {0.0, 0.0};
    double normalized_maximum[2] = {1.0, 1.0};
    double normal_hull_minimum[3] = {0.0, 0.0, 0.0};
    double normal_hull_maximum[3] = {0.0, 0.0, 0.0};
    double normal_hull_magnitude_upper = 0.0;
    bool bbox_coordinate_scale_valid = false;
    bool normal_hull_valid = false;
};


enum brep_status2_profile_map_kind {
    BREP_STATUS2_PROFILE_MAP_IDENTITY = 0,
    BREP_STATUS2_PROFILE_MAP_ARC = 1
};


/* One immutable piece of a status-2 revolution profile parameter map.
 * profile_domain is the piece's interval in the complete profile (a
 * PolyCurve segment slice mapped through an outer proxy when applicable).
 * segment_domain is the selected interval in the leaf segment's public
 * domain.  real_parameter records the oriented affine image of the top-level
 * piece endpoints in real_domain and therefore composes both leaf and outer
 * proxy orientation. */
struct brep_status2_profile_map_piece {
    ON_Interval profile_domain = ON_Interval::EmptyInterval;
    ON_Interval segment_domain = ON_Interval::EmptyInterval;
    ON_Interval real_domain = ON_Interval::EmptyInterval;
    double real_parameter[2] = {ON_UNSET_VALUE, ON_UNSET_VALUE};
    double arc_angle = 0.0;
    uint8_t kind = BREP_STATUS2_PROFILE_MAP_IDENTITY;
};


/* Derived, depth-specific data for one routing-cell/Bezier-span association.
 * The controls enclose the span restricted to the cell in homogeneous
 * coordinates.  They are rebuilt after cache load rather than serialized. */
struct brep_routing_cell_span_pack {
    ON_BoundingBox bbox;
    double bbox_coordinate_scale = 0.0;
    uint32_t span_index = UINT32_MAX;
    uint32_t control_begin = 0;
    uint32_t control_count = 0;
    uint32_t subpatch_begin = 0;
    uint32_t subpatch_count = 0;
    uint8_t order[2] = {0, 0};
    bool bbox_coordinate_scale_valid = false;
    bool controls_complete = false;
};


struct brep_face_record {
    ON_BoundingBox bbox;
    double bbox_coordinate_scale = 0.0;
    /* Conservative union of every prepared span's unnormalized normal hull.
     * It is a cheap direction-dependent rejection before a ray walks the
     * cell/span bindings of this face. */
    double normal_hull_minimum[3] = {0.0, 0.0, 0.0};
    double normal_hull_maximum[3] = {0.0, 0.0, 0.0};
    double normal_hull_magnitude_upper = 0.0;
    ON_Interval nurbs_domain[2];
    size_t span_begin = 0;
    size_t span_count = 0;
    size_t span_tree_root = 0;
    size_t routing_cell_begin = 0;
    size_t routing_cell_count = 0;
    size_t status2_profile_piece_begin = 0;
    size_t status2_profile_piece_count = 0;
    int face_index = -1;
    int nurb_form_status = 0;
    unsigned int routing_capability_flags = 0;
    unsigned int routing_risk_flags = 0;
    bool status2_revolution_singular_map = false;
    bool status2_revolution_interval_map = false;
    bool supported = false;
    bool bbox_coordinate_scale_valid = false;
    bool normal_hull_valid = false;
    bool span_tree_available = false;
    bool routing_has_correction_cell = false;
    bool routing_correction_cells_complete = false;
};


/* A balanced hierarchy over one face's contiguous Bezier spans.  Traversal
 * retains span order so bounded root collection stays deterministic. */
struct brep_prepared_span_node {
    ON_BoundingBox bbox;
    /* Union of the Bezier parameter rectangles below this node.  This lets
     * prep associate a SurfaceTree cell with spans through the already-built
     * balanced hierarchy instead of rescanning every span of the face. */
    ON_Interval surface_domain[2];
    double bbox_coordinate_scale = 0.0;
    size_t span_count = 0;
    bool cullable = false;
    bool bbox_coordinate_scale_valid = false;
    bool surface_domain_valid = false;
};


/* A balanced hierarchy over contiguous face records.  Keeping the original
 * order avoids perturbing the bounded prepared-root collection. */
struct brep_prepared_face_node {
    ON_BoundingBox bbox;
    double bbox_coordinate_scale = 0.0;
    size_t face_begin = 0;
    size_t span_count = 0;
    size_t supported_face_count = 0;
    size_t reparameterized_face_count = 0;
    size_t unsupported_face_count = 0;
    size_t left_child = 0;
    size_t right_child = 0;
    bool cullable = false;
    bool leaf = false;
    bool bbox_coordinate_scale_valid = false;
};


/* A compact immutable hierarchy over BREP face bounds.  Leaves retain their
 * source index, allowing callers to restore the original face order after
 * spatial selection. */
struct brep_face_bvh_node {
    ON_BoundingBox bbox;
    double bbox_coordinate_scale = 0.0;
    size_t left_child = 0;
    size_t right_child = 0;
    size_t index = 0;
    bool leaf = false;
    bool bbox_coordinate_scale_valid = false;
};


/* One oriented arc of the link obtained by intersecting a sufficiently small
 * sphere about a manifold vertex with the incident faces.  outgoing is the
 * tangent of edge_index directed away from the vertex.  face_index carries
 * this arc from outgoing to the next arc's outgoing tangent, with solid
 * directions on its left. */
struct brep_vertex_arc {
    ON_3dVector outgoing;
    ON_3dVector outward_normal;
    double clockwise_sweep = 0.0;
    int edge_index = -1;
    int face_index = -1;
};


struct brep_vertex_record {
    ON_3dPoint point;
    std::vector<brep_vertex_arc> arcs;
    int vertex_index = -1;
    bool planar = false;
    bool supported = false;
};


enum brep_prepared_support_flag {
    BREP_PREPARED_SUPPORT_SURFACE_DATA = 1u << 0,
    BREP_PREPARED_SUPPORT_SPAN_HIERARCHIES = 1u << 1,
    BREP_PREPARED_SUPPORT_FACE_HIERARCHY = 1u << 2,
    BREP_PREPARED_SUPPORT_FACE_BVH = 1u << 3,
    BREP_PREPARED_SUPPORT_EDGE_RECORDS = 1u << 4,
    BREP_PREPARED_SUPPORT_EDGE_CORRESPONDENCE = 1u << 5,
    BREP_PREPARED_SUPPORT_VERTEX_RECORDS = 1u << 6,
    BREP_PREPARED_SUPPORT_PACKED_SURFACE_CONTROLS = 1u << 7,
    BREP_PREPARED_SUPPORT_ROUTING_METADATA = 1u << 8,
    BREP_PREPARED_SUPPORT_ROUTING_FEATURE_CELLS = 1u << 9
};


// Discard these tables as a unit. The fast hierarchy and the original
// geometry remain live even when a deferred certificate is evicted.
struct brep_certification_data {
    // Stable until the last pin is released. Null for single-stage prep.
    struct brep_certification_entry *lazy_topology = nullptr;
    std::vector<unsigned char> repair_candidates;
    std::vector<brep_edge_record> edge_records;
    std::vector<brep_edge_span> edge_spans;
    std::vector<brep_edge_trim_cell> edge_trim_cells;
    std::vector<brep_trim_span> edge_trim_spans;
    std::vector<brep_face_record> face_records;
    std::vector<brep_surface_span> surface_spans;
    std::vector<brep_status2_profile_map_piece> status2_profile_map_pieces;
    std::vector<brep_routing_feature_cell> routing_feature_cells;
    std::vector<brep_routing_cell_span_pack> routing_cell_span_packs;
    std::vector<brep_routing_control_interval> routing_cell_span_controls;
    std::vector<brep_routing_subpatch_bbox> routing_cell_span_subpatches;
    std::vector<brep_directional_cell_span> directional_cell_spans;
    std::vector<brep_directional_subpatch> directional_subpatches;
    std::vector<brep_face_bvh_node> routing_correction_bvh_nodes;
    size_t routing_correction_bvh_root = (size_t)-1;
    /* Four homogeneous doubles per control, ordered span/U/V.  Spans retain
     * stable offsets and are bound to this immutable array after prep. */
    std::vector<double> packed_surface_controls;
    std::vector<brep_prepared_span_node> prepared_span_nodes;
    std::vector<brep_prepared_face_node> prepared_face_nodes;
    std::vector<brep_face_bvh_node> prepared_face_bvh_nodes;
    size_t prepared_face_bvh_root = (size_t)-1;
    std::vector<brep_vertex_record> vertex_records;
    unsigned int prepared_support_flags = 0;
    unsigned int routing_capability_flags = 0;
    unsigned int routing_risk_flags = 0;
    size_t routing_seeded_faces = 0;
    size_t routing_seeded_spans = 0;
    size_t routing_unqualified_faces = 0;
    size_t routing_unsupported_faces = 0;
    size_t routing_reparameterized_faces = 0;
    size_t routing_singular_spans = 0;
    size_t routing_periodic_faces = 0;
    size_t routing_inner_trim_faces = 0;
    size_t routing_boundary_faces = 0;
    size_t routing_nonmanifold_faces = 0;
    size_t routing_seam_faces = 0;
    int directional_cache_depth = 0;
    uint64_t directional_cache_generation = 0;
    /* Fixed storage allocated during prep.  Shot-time cache misses only
     * populate or replace these slots; they never allocate storage. */
    brep_directional_object_shared_cache *directional_object_cache = NULL;
    size_t directional_object_cache_bytes = 0;
    bool routing_metadata_complete = false;
    size_t routing_seeded_cells = 0;
    size_t routing_unsupported_cells = 0;
    size_t routing_trim_boundary_cells = 0;
    size_t routing_domain_boundary_cells = 0;
    size_t routing_correction_cells = 0;
    size_t routing_pack_cache_budget_bytes = 0;
    bool routing_feature_cells_complete = false;
    bool routing_hot_ranges_complete = false;
    bool routing_correction_bvh_complete = false;
    size_t prepared_supported_faces = 0;
    size_t prepared_reparameterized_faces = 0;
    size_t prepared_supported_edges = 0;
    size_t prepared_correspondence_edges = 0;
    size_t prepared_supported_vertices = 0;
};


struct brep_certification_entry {
    explicit brep_certification_entry(struct brep_specific *solid) : bs(solid) {}
    struct brep_specific *bs;
    std::once_flag once;
    std::once_flag topology_once;
    bool edge_overflow = false;
    std::atomic<bool> topology_ready{false};
    uint64_t profile_ready_ns = 0;
    size_t users = 0;
    size_t bytes = 0;
};


/**
 * The b-rep specific data structure for caching the prepared
 * acceleration data structure.
 */
struct brep_specific : brep_certification_data {
    // Zero for geometry prepared in model space. Otherwise one reference
    // per soltab plus one while the parallel database walk is active.
    std::atomic<size_t> local_users{0};
    ON_Brep *brep = NULL;
    BrepBoundingVolume *bvh = NULL;
    std::vector<brep_face_bvh_node> legacy_face_nodes;
    std::vector<size_t> boundary_offsets;
    std::vector<ON_BoundingBox> boundary_boxes;
    size_t legacy_face_root = (size_t)-1;
    std::vector<const brlcad::CurveTree *> ctrees;
    // Independent of evictable certification data. Published once per shared solid.
    std::once_flag recovery_once;
    brep_specific *recovery_tree = nullptr;
    int surface_tree_depth_limit = 0;
    int surface_tree_maximum_depth = 0;
    size_t surface_tree_nodes = 0;
    size_t surface_tree_leaves = 0;
    size_t curve_tree_leaves = 0;
    size_t surface_tree_build_microseconds = 0;
    int is_solid = 0;
    int plate_mode = 0;
    int plate_mode_nocos = 0;
    double plate_mode_thickness = 0.0;
    struct brep_deferred_cache *cache = NULL;
    std::optional<std::list<brep_certification_entry>::iterator> entry;
};

#endif /* LIBRT_PRIMITIVES_BREP_BREP_LOCAL_H */
/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
