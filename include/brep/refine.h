/*                  R E F I N E . H
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */
/** @file brep/refine.h
 * Bounded geometric refinement of assembled surface networks.
 */
#ifndef BREP_REFINE_H
#define BREP_REFINE_H

#include "common.h"
#include "brep/assembly.h"
#ifdef __cplusplus
#  include <array>
#endif
#include "bu/vls.h"

#ifdef __cplusplus
extern "C++" {

/** A straight feature of the reference mesh. The signed angle in
 * radians uses the directed edge and the normals of its left and right
 * triangles. Reversing both the edge and the order leaves it unchanged. */
struct brep_crease {
    ON_Line segment;
    double angle;
};

/** Sample the sewn edge network. Free edges contribute to face
 * perimeters but are excluded from internal length and normal jumps.
 * Junctions on a sheet boundary are exempt. */
struct BREP_EXPORT brep_seam_score {
    int faces = 0;
    size_t controls = 0;
    double length = 0;
    double integral = 0;
    double obtuse_length = 0;
    double perimeter_norm = 0;
    size_t ends = 0;
    size_t bends = 0;
    double mean_square = 0;

    void junction(const std::vector<ON_3dVector> &outward);
    // A reference requests signed crease residuals and includes
    // internal full-multiplicity knots on full-domain grids.
    bool measure(const ON_Brep &b, double tolerance, bool allow_boundary = false, bool shape = false,
	    const std::vector<brep_crease> *reference = nullptr);
};

struct brep_refine_options {
    double crease = 45;
    int tensor = 0;
    int smooth = 0;
    int keep_knots = 0;
};

/** Refine a newly assembled shell in brep_assemble_patches order.
 * Sharp flags are indexed by segment ID. Both limits are distances
 * in model units. The @p budget limits error relative to the mesh,
 * including the error already recorded in each patch's bound.
 * The sewing limit (@p tolerance) bounds the gap to a face's
 * shared 3D edge. A change made to match that edge still counts
 * against the budget. Rejected fits keep the baseline.
 */
BREP_EXPORT void
brep_refine_shell(ON_Brep &out, const std::vector<brep_patch> &patches,
	const std::vector<bool> &sharp, const std::vector<double> &bounds,
	const brep_refine_options &opt, double budget, double tolerance, bu_vls *log);

/** Also return a candidate with reduced degree after tangent fitting.
 * Pass a separate output. If nonempty, compare its seams against the
 * full fit before use. */
BREP_EXPORT void
brep_refine_shell(ON_Brep &out, const std::vector<brep_patch> &patches,
	const std::vector<bool> &sharp, const std::vector<double> &bounds,
	const brep_refine_options &opt, double budget, double tolerance, bu_vls *log,
	ON_Brep *reduced);

/** Try to straighten the shared cuts of a grouped chart fit. Supply
 * the original assembly and budgets, before any refinement. On success
 * compare the result against the original fit before adopting it. */
BREP_EXPORT bool
brep_route_shell(ON_Brep &out, const std::vector<brep_patch> &patches,
	const std::vector<bool> &sharp, const std::vector<double> &bounds,
	const brep_refine_options &opt, double budget, double tolerance, bu_vls *log,
	ON_Brep *reduced);

// Adaptive spacing includes the uniform reduction as a fallback.
enum class brep_anchor_knots { keep, uniform, adaptive };

struct brep_anchor_result {
    size_t lofts = 0;
    size_t loft_cells = 0;
    // Only for loft trials. The first lofts faces are the closed bands.
    // Preserve input indices through pairing and consolidation so a
    // residual fit never has to infer adjacency from coincident points.
    std::vector<int> vertex_source;
    std::vector<std::vector<std::array<int,3>>> face_sources;
    size_t paired = 0;
    size_t groups = 0;
    size_t removed = 0;
    size_t largest = 0;
    size_t interior = 0;
    size_t knots_removed = 0;
    size_t controls_removed = 0;
    size_t reparameterized = 0;
    size_t simultaneous = 0;
    double rms_reduced = 0;
    size_t curved_edges = 0;
    size_t joints = 0;
    double bound = 0;
    double rms_before = 0;
    double rms_after = 0;
};

/** Rebuild one consistently oriented triangle shell with interpolated
 * vertices. Limit and sewing tolerance are independent model distances.
 * Crease is in degrees [0,90]. The bound uses corresponding barycentric
 * parameters on each input triangle. RMS normal jumps (degrees) are
 * sampled on retained smooth edges before and after the joint solve.
 * Consolidation stores adjoining panels as spans of one surface.
 * Grid nodes always interpolate the source vertices. Adaptive
 * spacing can move their parameters along either tensor axis.
 * Both reduction modes may adjust shared smooth edge derivatives.
 * Simultaneous counts joins reduced in batches of two or more lines.
 * rms_reduced uses the same joins after all accepted removals.
 * With lofts enabled, require consolidation and at least one closed
 * run of quad rings. This mode uses the full distance allowance
 * between fixed vertices instead of a curvature-dependent envelope.
 * A single protected longitudinal edge between two smooth rings
 * can become an internal cubic knot of multiplicity three. Both
 * tangent planes match the input at the midpoint of the edge.
 * loft_cells counts paired triangles in the resulting lofts as quads.
 * Optional per-vertex directions bias loft pairing toward transverse
 * sections. Their lengths in [0,1] express confidence, with zero at
 * ambiguous junctions. They never change the geometric tests.
 * Leave output unchanged on failure. */
BREP_EXPORT bool
brep_fit_anchored(ON_Brep &out, const std::vector<ON_3dPoint> &points,
	const std::vector<std::array<int,3>> &triangles, double limit,
	double crease, double tolerance, brep_anchor_result &result,
	bool consolidate = true, brep_anchor_knots knots = brep_anchor_knots::adaptive,
	bool lofts = false, const std::vector<ON_3dVector> &directions = {});

/** A single-span bicubic graph over an oriented triangle disk.
 * Triangles index the input mesh. The first rim_size entries of
 * vertices and uv form the counterclockwise trim polygon, without
 * repeating its first point. The remaining entries map the interior
 * vertices. Interpolate UV affinely on each source triangle.
 * The fitted supports do not imply sewn B-Rep topology. */
struct brep_surface_region {
    ON_NurbsSurface surface;
    std::vector<int> triangles;
    std::vector<int> vertices;
    std::vector<ON_2dPoint> uv;
    size_t rim_size = 0;
    double bound = 0;
    double vertex_error = 0;
};

/** Coordinated fit over the region layout. Each source boundary
 * has one 3D curve and shared endpoints. Faces may be split to
 * satisfy the original triangle bounds. initial_gap bounds the
 * separation of the input traces before the joint fit. */
struct brep_region_joints {
    ON_Brep brep;
    size_t supports = 0;
    size_t transitions = 0;
    size_t refits = 0; // Whole-support solves before local backtracking.
    // Final face index and affine UV correspondence per input triangle.
    std::vector<int> face;
    std::vector<std::array<ON_2dPoint,3>> uv;
    double initial_gap = 0;
    double bound = 0;
    double vertex_error = 0;
};

/** Partition an oriented mesh into bounded supporting surfaces.
 * Limit and vertex_limit are absolute model distances, with
 * 0 <= vertex_limit <= limit. Zero pins every vertex to roundoff.
 * Crease in degrees (0,90] protects sharp edges and bounds local
 * normal departure. Free and sharp edges remain straight and fixed.
 * Each triangle belongs to one region, possibly a singleton.
 * Supply joints for a conforming B-Rep as well as the independent
 * support layout. The returned regions describe the initial fits.
 * Leave output unchanged on invalid input or failed certification. */
BREP_EXPORT bool
brep_fit_regions(const std::vector<ON_3dPoint> &points,
	const std::vector<std::array<int,3>> &triangles, double limit,
	double vertex_limit, double crease, std::vector<brep_surface_region> &out,
	brep_region_joints *joints = nullptr);

/** Construct the six rational patches of a unit Cobb sphere centered
 * at the origin. The optional unsewn form is for open shell tests. */
BREP_EXPORT bool
brep_cobb_sphere(ON_Brep &out, bool unsewn = false);

struct brep_spherical_level {
    size_t faces = 0;
    size_t controls = 0;
    size_t reversed = 0;
    double vertex_error = 0;
    double peak = 0;
    double rms = 0;
};

struct brep_spherical_result {
    // Unit directions of the selected map in input vertex order.
    // The first level always describes the original seed. Normalize affine
    // interpolation on a triangle to obtain its spherical image.
    std::vector<ON_3dVector> directions;
    std::vector<brep_spherical_level> levels;
};

/** Experimental six-chart fit on a connected, outward oriented,
 * closed triangle mesh of genus zero. Check the initial rational
 * sphere first. Relax stretched chart interiors, then allow local
 * movement across pairs of charts while pinning their junctions.
 * Compare bicubic layouts with moving and fixed seams. Prefer fixed
 * seams if they reduce face or control count without increasing the
 * other. Retry the original correspondence if both fail.
 * Adjacent tiles share a positional boundary spline. Knot removal
 * preserves these splines and retests both original and reduced grids.
 * Fit first interior rows toward common tangent planes across paired
 * trim intervals. Accept only sampled improvements that pass the
 * original position and orientation checks. Then try removing simple
 * knot lines independently, starting with the smallest control-hull
 * changes. This selects a nonuniform subset of the tile grid. Keep
 * shared 3D curves unchanged and require an improvement in sampled
 * tangent energy for each removal. G1 is not guaranteed.
 * Limit is a model-space sample tolerance. Validation uses corners,
 * edge midpoints and centroids. Adaptive tiles also check triangle
 * quarter sites, both incident normals along mesh edges, and the
 * center and four quarter sites per span. Check more densely at
 * sharp turns and near tile boundaries. The solve reserves 20% of
 * the tolerance for variation between sites. This is not a global error or
 * self-intersection certificate. max_controls limits the sum of
 * retained tensor net sizes per level, counting shared rows on each
 * incident face. Leave out unchanged on failure. The report retains
 * the map and completed trials even when the budget is insufficient. */
BREP_EXPORT bool
brep_fit_spherical(ON_Brep &out, const std::vector<ON_3dPoint> &points,
	const std::vector<std::array<int,3>> &triangles, double limit,
	size_t max_controls, brep_spherical_result &report);

struct brep_smooth_result {
    size_t interiors = 0;
    size_t joints = 0;
    double bound = 0;
};

/** Reduce tangent jumps on an existing valid B-Rep. Limit is a
 * positive model-space displacement from this input, crease is in
 * degrees (0,90]. Leave topology, trim curves and shared edges fixed.
 * Return false on invalid input or failed validation, with no edits.
 * A successful no-op reports zero interiors and joints. */
BREP_EXPORT bool
brep_smooth(ON_Brep &brep, double limit, double crease, brep_smooth_result &result);

}
#endif
#endif
