/** @file opennurbs_fit.h
 *
 * Extensions to the openNURBS library, based off of Thomas Mörwald's
 * surface fitting code in the Point Cloud Library (pcl). His code is
 * BSD licensed:
 *
 *  Copyright (c) 2011, Thomas Mörwald, Jonathan Balzer, Inc.
 *  All rights reserved.
 *
 *  Redistribution and use in source and binary forms, with or without
 *  modification, are permitted provided that the following conditions
 *  are met:
 *
 *   * Redistributions of source code must retain the above copyright
 *     notice, this list of conditions and the following disclaimer.
 *   * Redistributions in binary form must reproduce the above
 *     copyright notice, this list of conditions and the following
 *     disclaimer in the documentation and/or other materials provided
 *     with the distribution.
 *   * Neither the name of Thomas Mörwald or Jonathan Balzer nor the names of its
 *     contributors may be used to endorse or promote products derived
 *     from this software without specific prior written permission.
 *
 *  THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 *  "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 *  LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS
 *  FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE
 *  COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT,
 *  INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING,
 *  BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 *  LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
 *  CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 *  LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN
 *  ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 *  POSSIBILITY OF SUCH DAMAGE.
 *
 */

#ifndef BREP_OPENNURBS_FIT_H
#define BREP_OPENNURBS_FIT_H

#include "brep/defines.h"

#ifdef __cplusplus
#include <array>
#include <memory>
#include <vector>

namespace on_fit {

/** A control point is an affine combination of shared XYZ unknowns.
 * Use the same index on both sides of a seam to enforce position
 * exactly. The caller supplies compatible boundary knots, weights
 * and ordering, including reversal where necessary. */
struct ControlTerm {
    int index;
    double coefficient = 1.0;
};

struct Patch {
    ON_NurbsSurface surface;
    /** One row per CV, indexed by i * CVCount(1) + j. Indices across
     * the network must be dense starting at zero. An empty map on
     * a single patch gives each CV its own unknown. In an explicit
     * map an empty row fixes that CV at its input position. */
    std::vector<std::vector<ControlTerm>> controls;
};

struct Sample {
    size_t patch;
    ON_2dPoint uv;
    double weight = 1.0;  /**< Positive multiplier on the residual. */
};

/** Fixed-parameter least squares for one patch or a patch network.
 * The solver owns a snapshot of the bases, control maps and samples.
 * Changing coordinates alone requires only another solve. */
class NurbsSolve {
public:
    BREP_EXPORT NurbsSolve();
    BREP_EXPORT ~NurbsSolve();
    NurbsSolve(const NurbsSolve &) = delete;
    NurbsSolve &operator=(const NurbsSolve &) = delete;

    /** Reject invalid maps, parameters and rank-deficient systems.
     * Failure discards the previous factorization. Smoothing weights
     * multiply control cage Laplacian rows. */
    BREP_EXPORT bool assemble(const std::vector<Patch> &patches, const std::vector<Sample> &samples,
	    double interior_smoothness = 0.0, double boundary_smoothness = 0.0);

    /** One target point per sample in assembly order. Results are
     * replaced together on success. Optional errors are unweighted
     * 3D distances evaluated on the fitted surfaces. */
    BREP_EXPORT bool solve(const std::vector<ON_3dPoint> &points, std::vector<ON_NurbsSurface> &surfaces,
	    std::vector<double> *errors = nullptr) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

/** One regular bicubic of a curved triangle layout. Indices 0 through
 * 5 are the six boundary vertices in traversal order, starting at the
 * first triangle corner. Index 6 is the center. When needed, 7 through
 * 12 form an interior ring. Indices are local to this triangle. */
struct TrianglePatch {
    std::array<int,4> corners;
    ON_NurbsSurface surface;
    double bound;
};

/** Construct patches over a nondegenerate oriented reference triangle.
 * Supply two cubic Bezier control rows per side in boundary order,
 * corresponding to the two halves of the straight reference side.
 * Adjacent rows must share endpoints. No prescribed control is moved.
 * Each bound compares a patch to its corresponding planar reference
 * cell over the full parameter square. The caller is responsible for
 * boundary simplicity and consistent curves across triangles.
 * Failure leaves the previous result unchanged. */
BREP_EXPORT bool
seed_triangle(const std::array<ON_3dPoint,3> &triangle,
	const std::array<std::array<ON_3dPoint,4>,6> &boundary,
	double tolerance, std::vector<TrianglePatch> &result);

/** Construct one bicubic per boundary vertex of an oriented triangle disk.
 * The first n vertices are the outer cycle in traversal order. Supply
 * 2*n consecutive cubic Bezier rows as in seed_triangle. Tile i runs
 * from corner i to the outgoing midpoint, center and incoming midpoint.
 * Preserve all marked edges by cutting the mesh before forming disks.
 *
 * Requires a strictly convex projection along the area normal. The bound
 * covers the original triangles and the curved fan in both directions.
 * A false result (including an inconclusive bound) leaves outputs intact.
 * Callers must check curved boundary simplicity and neighboring sheets. */
BREP_EXPORT bool
seed_disk(const std::vector<ON_3dPoint> &vertices,
	const std::vector<std::array<int,3>> &triangles,
	const std::vector<std::array<ON_3dPoint,4>> &boundary,
	double tolerance, std::vector<ON_NurbsSurface> &result, double &bound);

/** Propagate required midpoint splits across a quadrilateral chart.
 * Edge IDs index split. Give each cell's four IDs in traversal order,
 * using the same ID on either side of a seam. Mark a side true if it
 * must retain both rows, including interfaces with triangle patches.
 * This only adds splits. Invalid incidence leaves split unchanged. */
BREP_EXPORT bool
chart_subdivisions(const std::vector<std::array<int,4>> &cells,
	std::vector<bool> &split);

/** Try shorter paths between required splits or to a free boundary.
 * Uses the same edge conventions as chart_subdivisions. Adjacent splits
 * use three patches. Keep the straight layout on components without
 * a patch-count improvement. The caller must still validate the geometry
 * with seed_quad and fall back if a transition cannot be certified. */
BREP_EXPORT bool
chart_transitions(const std::vector<std::array<int,4>> &cells,
	std::vector<bool> &split);

/** A regular patch with a two-sided distance bound to its local
 * reference domain, in model units. */
struct ChartPatch {
    ON_NurbsSurface surface;
    double bound;
    // 0..3 are input vertices, 4..7 their outgoing midpoints, 8 the hub.
    std::array<int,4> corners;
};

/** Fit a quadrilateral chart cell over triangles (0,1,2) and (0,2,3).
 * The cell must be strictly convex in projection along its area normal.
 * Each oriented side supplies one cubic Bezier row, or two rows for
 * the halves of that side. The number of split sides must be even.
 * Share rows in reverse order with adjacent cells. Preserve marked
 * edges by excluding their diagonals when forming cells.
 *
 * Opposite splits give a rectangular grid in row-major order along
 * side 0. Adjacent splits give three patches in boundary order starting
 * at the first of the two consecutive split sides.
 * The per-patch bound includes nonplanarity of the source triangles
 * and displacement from the prescribed boundary. Failure leaves
 * result unchanged. Callers check neighboring cells and sheet overlap. */
BREP_EXPORT bool
seed_quad(const std::array<ON_3dPoint,4> &vertices,
	const std::array<std::vector<std::array<ON_3dPoint,4>>,4> &sides,
	double tolerance, std::vector<ChartPatch> &result);

/** Try one constrained smoothing step at an unmarked interior vertex.
 * Supply all incident patches with consistent chart-wide corner IDs,
 * their cumulative bounds, and only the original source triangles
 * supporting this vertex on this sheet. Exclude feature vertices and
 * their protected spokes. The outer control rows are fixed.
 *
 * Success moves the vertex onto the source along the local normal
 * and improves mean patch quality within tolerance. Neither the worst
 * chord nor the worst tangent corner score of any patch may decrease.
 * Failure (including ambiguous projection) leaves the ring unchanged. */
BREP_EXPORT bool
smooth_chart_vertex(int vertex,
	const std::vector<std::array<ON_3dPoint,3>> &support,
	double tolerance, std::vector<ChartPatch> &ring);

/** Simplify a rectangular array of polynomial bicubics packed as a
 * clamped surface with triple breaks in both directions. The caller
 * excludes protected internal seams. The outer curves retain their
 * parameterizations to roundoff. Incoming bounds are indexed u-fast
 * (u + number_of_u_spans * v), in model units.
 *
 * Fit lower degrees and remove redundant knot copies where possible.
 * Each original span must retain a positive projected Jacobian and
 * satisfy its own remaining tolerance. Success strictly reduces the
 * control count and returns the largest cumulative bound. Failure,
 * including an inconclusive test, leaves both outputs unchanged. */
BREP_EXPORT bool
reduce_bicubic_region(const ON_NurbsSurface &region,
	const std::vector<double> &bounds, double tolerance,
	ON_NurbsSurface &result, double &bound);

/** A single supporting surface and one UV curve per original exterior
 * span, in counterclockwise order starting with the bottom edge. */
struct TrimmedRegion {
    ON_NurbsSurface surface;
    std::vector<ON_NurbsCurve> trims;
    double bound = 0.0;
};

/** Fit a quadratic height field along the supplied projection axis.
 * Input layout and span bounds follow reduce_bicubic_region. Require
 * a simple projected boundary, positive projected Jacobians and
 * agreement along every exterior curve within edge_tolerance. The
 * total distance to the reference must remain within tolerance.
 * No change to the output on failure. */
BREP_EXPORT bool
fit_trimmed_quadratic(const ON_NurbsSurface &region,
	const std::vector<double> &bounds, ON_3dVector axis,
	double tolerance, double edge_tolerance, TrimmedRegion &result);

/** Compact a nonrational strip of degree at most three, with full
 * break multiplicities and one span across its width.
 * Join planar runs by trimming the extended rulings and retain the
 * other polynomial spans. Preserve the original 3D edges. The UV
 * curves match their loci and may use different parameter speeds.
 * The prior bound applies to the entire strip. Failure leaves the
 * output unchanged. */
BREP_EXPORT bool
fit_trimmed_strip(const ON_NurbsSurface &strip, double prior,
	double tolerance, double edge_tolerance, TrimmedRegion &result);

/** Fit a C1 piecewise quadratic graph over a simple projected chart.
 * axis specifies the height direction, across projected into its
 * perpendicular plane specifies U. Add simple knots in U or V at
 * projected trim joins or arc midpoints, up to max_spans total
 * tensor-product spans. Each knot permits a change in directional
 * curvature. Mixed curvature is constant throughout the chart.
 * Input, error guarantees and failure semantics as for
 * fit_trimmed_quadratic. */
BREP_EXPORT bool
fit_trimmed_graph(const ON_NurbsSurface &region,
	const std::vector<double> &bounds, ON_3dVector axis,
	ON_3dVector across, int max_spans, double tolerance,
	double edge_tolerance, TrimmedRegion &result);

/** Re-space interior knots where both opposing boundary splines
 * admit the same positive ratio of adjacent parameter intervals.
 * Reduce the resulting tensor surface with the per-cell guarantees
 * of reduce_bicubic_region. Return a linear UV trim for every old
 * exterior span, preserving its normalized parameter. Reject when
 * there is no compatible change of spacing or no control savings
 * relative to the input. Failure leaves the output unchanged. */
BREP_EXPORT bool
fit_trimmed_tensor(const ON_NurbsSurface &region,
	const std::vector<double> &bounds, double tolerance,
	double edge_tolerance, TrimmedRegion &result);

/** Fit the complete tensor-product space in the chart's rectangular
 * parameters. Hold both pairs of exterior curves fixed and solve for
 * the three coordinates of all interior controls together. Try degrees
 * one through three and refine at source cell boundaries. Each cell
 * retains its own error allowance as in reduce_bicubic_region.
 *
 * max_spans and max_controls limit the products over U and V. Prefer
 * fewer spans, then fewer controls. Success requires a reduction in
 * either count relative to the input. On failure result is unchanged.
 * The returned UV lines preserve each exterior span's local parameter. */
BREP_EXPORT bool
fit_tensor_region(const ON_NurbsSurface &region,
	const std::vector<double> &bounds, int max_spans, int max_controls,
	double tolerance, double edge_tolerance, TrimmedRegion &result);

/** Original bicubic Bezier cell with counterclockwise corner IDs.
 * Side i runs from vertex i to vertex (i+1)%4, starting at (0,0)
 * along +U. Vertex IDs express topology, never inferred proximity.
 * A shared side can disappear only with permission from both cells.
 * Leave feature edges and other required splines unmarked. */
struct ChartCell {
    std::array<std::array<ON_3dPoint,4>,4> controls;
    std::array<int,4> vertices = {};
    std::array<bool,4> removable = {};
    double bound = 0.0;
};

struct ChartSide {
    size_t cell;
    int side;
};

/** Fit a connected oriented disk of original cells from neighboring
 * charts. Supply the complete union, including every original bound.
 * Try a projected trimmed support and, for rectangular grids, a joint
 * XYZ tensor fit. Require a simple exterior, matching internal curves
 * and the original per-cell and sewing tolerances. Caps are totals.
 * On success boundary[i] identifies the original side for trims[i].
 * Retain its 3D edge and orientation when rebuilding topology.
 * Failure leaves both outputs unchanged. */
BREP_EXPORT bool
fit_chart_union(const std::vector<ChartCell> &cells, int max_spans,
	int max_controls, double tolerance, double edge_tolerance,
	TrimmedRegion &result, std::vector<ChartSide> &boundary);

/** A bicubic map from each original cell to a common parameter plane.
 * The four-by-four controls are ordered as in ChartCell. */
using ChartUV = std::array<std::array<ON_2dPoint,4>,4>;

/** Fit a trimmed tensor product over an arbitrary oriented disk with
 * UV controls in [0,1]^2. An empty map vector requests automatic
 * parameterization. Require matching shared UV traces, a simple rim
 * and positive map Jacobians. Try one simple knot per direction,
 * including through cell interiors. Exterior samples constrain the
 * XYZ solve. Subdivide the original cells and bound all overlapping
 * polynomial pieces to certify the local and sewing tolerances.
 * Reject unresolved candidates at the subdivision limit. Prefer
 * higher continuity through C2 at simple knots. Use sampled
 * normal jumps and changes along the rim to rank certified fits.
 * Keep the first feasible fit's peak normal discrepancy and the
 * drift on each non-removable rim side as upper limits. These
 * samples do not guarantee tangency to neighboring faces.
 * Caps and output ordering follow fit_chart_union. */
BREP_EXPORT bool
fit_freeform_union(const std::vector<ChartCell> &cells, const std::vector<ChartUV> &uv,
	int max_spans, int max_controls, double tolerance, double edge_tolerance,
	TrimmedRegion &result, std::vector<ChartSide> &boundary);

/** A positively oriented interval on a rectangular face. Sides
 * follow ChartCell order. Parameters are fractions along that side. */
struct TangentSide {
    int side;
    double begin = 0;
    double end = 1;
};

/** Reduce the sampled normal jump across an explicitly smooth
 * joint. The two intervals must traverse the same curve in opposite
 * directions at matching fractional parameters. Use only natural
 * sides of clamped, nonrational tensor faces of degrees 1 to 3.
 * Exclude sharp edges. Keep shared 3D splines and trims in place.
 *
 * Only the first interior rows may move. Lock controls affecting
 * the tangent planes of other sides or other intervals. Add a
 * control-hull displacement bound to each supplied prior bound.
 * Require regular affected spans and improvement on an independent
 * sampling grid. This is not an exact G1 constraint.
 * Failure, including no available freedom, leaves both faces and
 * their bounds unchanged. */
BREP_EXPORT bool
fit_joint_tangents(ON_NurbsSurface &a, TangentSide first, double &bound_a,
	ON_NurbsSurface &b, TangentSide second, double &bound_b,
	double tolerance, double edge_tolerance);

/** Fit a biquadratic or bicubic tensor product to a piecewise
 * bilinear grid with unit knot intervals starting at zero. Bounds
 * are indexed u-fast. A negative bound marks a cell outside the
 * trim. The caller excludes creases and supplies a regular grid.
 * Fix the rim and its first derivatives. Require a lower sampled
 * normal jump energy without raising the sampled peak, a positive
 * projected Jacobian on every span and a cumulative control hull
 * bound within tolerance on each active cell. With remove_knots,
 * interior knots may lose copies or disappear. Reinsert them to recover
 * the original cell layout for further hull tests. This does not imply
 * exact tangent continuity. Leave result unchanged on failure. */
BREP_EXPORT bool
smooth_trimmed_grid(const ON_NurbsSurface &grid, const std::vector<double> &bounds,
	double tolerance, size_t max_controls, ON_NurbsSurface &result, bool remove_knots = true);

/** Compact a smoothed, fully split loft on the original bilinear
 * grid's possibly nonuniform parameters. The rails run along v.
 * Preserve all four traces and the inward derivatives on the rails.
 * Ends must be free or sharp, with any crease checked by the caller.
 * Bounds are u-fast distance certificates for the bilinear cells.
 * Recheck the total displacement and projected regularity on those
 * cells, and compare sampled normal jumps to the unreduced surface.
 * Return false without changing result if no smaller net qualifies. */
BREP_EXPORT bool
compact_loft_grid(const ON_NurbsSurface &grid, const ON_NurbsSurface &smooth,
	const std::vector<double> &bounds, double tolerance, double sewing,
	ON_3dVector axis, bool lower_degree, ON_NurbsSurface &result);

/** Sufficient control hull test for a positive projected Jacobian
 * throughout a unit-domain polynomial bicubic Bezier surface.
 * False includes inconclusive subdivision and invalid inputs. */
BREP_EXPORT bool
bicubic_regular(const ON_NurbsSurface &surface, ON_3dVector axis);

/** Replace one connected disk of unit-domain, nonrational bicubic
 * Bezier surfaces with a coarser disk. Supply consistently oriented
 * layouts with the same outer boundary. A new boundary span may
 * concatenate exact restrictions of that span. The caller must split
 * disks at protected interior features.
 *
 * All four boundary rows of every candidate remain fixed. Only the
 * four interior CVs can change. Success requires positive projected
 * Jacobians and a two-sided distance bound no larger than tolerance.
 * The bound applies to the supplied source surfaces, in model units.
 * Comparison uses floating point with a roundoff allowance. Failure
 * (including inconclusive subdivision) leaves both outputs unchanged.
 */
BREP_EXPORT bool
fit_bicubic_disk(const std::vector<ON_NurbsSurface> &source,
	const std::vector<ON_NurbsSurface> &layout, ON_3dVector axis,
	double tolerance, std::vector<ON_NurbsSurface> &result, double &bound);

using vector_vec3d = std::vector<ON_3dVector>;

struct NurbsDataSurface {
    vector_vec3d interior, boundary;
    std::vector<double> interior_weight, boundary_weight;
    std::vector<ON_2dPoint> interior_param, boundary_param;
};

/** Alternating closest-point projection and surface fitting for a
 * single open patch. Data is caller-owned and must outlive the fit. */
class FittingSurface {
public:
    struct Parameter {
	double interior_weight = 1.0;
	double boundary_weight = 1.0;
	double interior_smoothness = 1.0e-6;
	double boundary_smoothness = 1.0e-6;
    };

    ON_NurbsSurface m_nurbs;

    BREP_EXPORT FittingSurface(NurbsDataSurface *data, const ON_NurbsSurface &surface);
    BREP_EXPORT FittingSurface(int order, NurbsDataSurface *data, ON_3dVector z = ON_3dVector::ZAxis);
    /** Return an empty surface for invalid or collinear input. */
    BREP_EXPORT static ON_NurbsSurface initNurbsPCABoundingBox(int order, NurbsDataSurface *data,
	    ON_3dVector z = ON_3dVector::ZAxis);
    BREP_EXPORT static ON_NurbsSurface initNurbs4Corners(int order, ON_3dPoint ll, ON_3dPoint lr,
	    ON_3dPoint ur, ON_3dPoint ul);

    /** Insert one knot per nonempty span in direction 0 or 1. */
    BREP_EXPORT bool refine(int dim);
    /** Reproject samples, using interior_param as initial guesses
     * when supplied. Zero group weight disables that group. */
    BREP_EXPORT bool assemble(const Parameter &param);
    bool assemble() { return assemble(Parameter{}); }
    /** Apply one assembled step, with 0 < damping <= 1. */
    BREP_EXPORT bool solve(double damping = 1.0);

private:
    NurbsDataSurface *m_data;
    NurbsSolve solver;
    std::vector<ON_3dPoint> targets;
};

} // namespace on_fit
#endif
#endif /* BREP_OPENNURBS_FIT_H */
