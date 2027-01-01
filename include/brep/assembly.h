/*                    A S S E M B L Y . H
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */
/** @file brep/assembly.h
 *
 * Assemble independently constructed trimmed faces into shared OpenNURBS
 * topology.  The optional simplifiers compact the result.
 */

#ifndef BREP_ASSEMBLY_H
#define BREP_ASSEMBLY_H

#include "common.h"
#include "brep/defines.h"

#ifdef __cplusplus
#  include <string>
#  include <vector>
#endif

__BEGIN_DECLS

#ifdef __cplusplus
extern "C++" {

enum brep_assembly_error {
    BREP_ASSEMBLY_OK = 0,
    BREP_ASSEMBLY_INVALID_TOLERANCE,
    BREP_ASSEMBLY_VERTEX_MERGE_FAILED,
    BREP_ASSEMBLY_EDGE_MERGE_FAILED,
    BREP_ASSEMBLY_CULL_FAILED,
    BREP_ASSEMBLY_ORIENTATION_FAILED,
    BREP_ASSEMBLY_VALIDATION_FAILED,
    BREP_ASSEMBLY_TOLERANCE_FAILED,
    BREP_ASSEMBLY_INVALID_LAYOUT,
    BREP_ASSEMBLY_ARC_MISMATCH
};

struct brep_assembly_result {
    int input_naked_edges = 0;
    int merged_edges = 0;
    int ambiguous_edges = 0;
    int remaining_naked_edges = 0;
    int nonmanifold_edges = 0;
    bool oriented = false;
    bool valid = false;
    bool solid = false;
    enum brep_assembly_error error = BREP_ASSEMBLY_OK;
    std::string validation_log;
};

/** A segment of a rectangular patch side, traversed counterclockwise
 * in UV. End is the cumulative fraction along the side, in (0,1].
 * A nonnegative edge ID must occur exactly twice. Reversed denotes
 * traversal against that edge's canonical direction. Use -1 for a
 * free boundary that must remain open, even on coincident geometry. */
struct brep_patch_arc {
    int edge;
    double end;
    bool reversed = false;
};

struct brep_patch {
    const ON_NurbsSurface *surface = nullptr;
    /** South, east, north, west. An empty side is one free boundary.
     * A nonempty side must partition the entire side in order. */
    std::vector<brep_patch_arc> sides[4];
};

/** Build a B-Rep from nonsingular rectangular charts. Split edges and
 * 2D trims at arc endpoints without subdividing the underlying surfaces.
 * Each declared pair must agree geometrically within tolerance. No
 * additional joins are inferred. The output is replaced only on success.
 * Open layouts are allowed. Inspect result.solid for closed models. */
extern BREP_EXPORT bool
brep_assemble_patches(ON_Brep &output, const std::vector<brep_patch> &patches,
	double tolerance, brep_assembly_result *result = NULL);

/** Replace planar rectangular NURBS charts by polygonally trimmed
 * bilinear NURBS faces.  This opt-in operation is for assembled patches
 * with linear perimeter segments.  The tolerance is an absolute distance
 * for testing coplanarity and coincidence, not a mesh fitting budget.
 * Protected edge indices refer to the input B-Rep.  Internal edges can
 * disappear, and compaction renumbers topology.  Replacement faces
 * do not inherit per-face attributes.  Returns the number of new planar
 * faces, zero if unchanged, or -1 on failure without changing the input.
 */
extern BREP_EXPORT int
brep_simplify_planar_patches(ON_Brep &brep, double tolerance,
	const std::vector<int> &protected_edges = {});

/** Approximate complete annular walls between parallel planar caps
 * by right circular cylinders or truncated cones.  This opt-in pass
 * refits BOTH circular boundaries and the incident planar trims.
 * max_deviation is an absolute distance to the input B-Rep, distinct
 * from the geometric coincidence tolerance.  Protected edge indices
 * refer to the input and exclude both seams and rims from recovery.
 * Requires an oriented closed manifold.  Compaction renumbers topology
 * and replacement faces do not inherit attributes.  Returns the number
 * of walls recovered, zero if unchanged, or -1 on failure without edits.
 */
extern BREP_EXPORT int
brep_recover_developable_patches(ON_Brep &brep, double max_deviation,
	double tolerance, const std::vector<int> &protected_edges = {});

/** Recover cylindrical and conical sectors and closed oblique walls.
 * Oblique cuts and a piecewise planar rim opposite a common cap are
 * supported. Straight sides and plane junctions remain fixed.
 * The two polygonal rim runs may move within max_deviation of the
 * input B-Rep. Run after complete wall recovery if both are desired.
 * Protected input edges exclude incident wall strips. Return values,
 * compaction and tolerance conventions match full wall recovery.
 */
extern BREP_EXPORT int
brep_recover_developable_sectors(ON_Brep &brep, double max_deviation,
	double tolerance, const std::vector<int> &protected_edges = {});

/** Recover cylindrical or conical interiors of rectangular charts.
 * Where an existing straight isocurve joins matching rim vertices,
 * the outer part of the chart can remain as an exact transition.
 * May add faces, but requires a net reduction in surface controls.
 * Use after sector recovery. Error budgets, compaction and return
 * values follow brep_recover_developable_sectors. Protected edges
 * may be reused unchanged but cannot be replaced by new rim arcs.
 */
extern BREP_EXPORT int
brep_recover_developable_interiors(ON_Brep &brep, double max_deviation,
	double tolerance, const std::vector<int> &protected_edges = {});

/** Bound whether two curves trace the same locus within @p tolerance.
 * Returns false when refinement cannot establish coincidence within its
 * work limit.  Point samples alone never establish a match. */
extern BREP_EXPORT bool
brep_curves_coincident(const ON_Curve &first, const ON_Curve &second,
	double tolerance, bool *reversed = NULL);

/**
 * Merge unambiguous pairs of coincident naked edges in place.
 *
 * Each retained edge acquires the trims from its duplicate.  Face pcurves are
 * not changed.  Returns the number of merged edges, or -1 on an OpenNURBS
 * topology error.  Ambiguous matches are deliberately left naked.
 */
extern BREP_EXPORT int
brep_stitch_naked_edges(ON_Brep &brep, double tolerance,
	brep_assembly_result *result = NULL);

/**
 * Derive edge tolerances required by authored vertex and trim endpoints.
 * Geometry is not changed; existing larger tolerances are preserved.
 */
extern BREP_EXPORT bool
brep_set_edge_endpoint_tolerances(ON_Brep &brep, double minimum_tolerance);

/** Make face orientations consistent in a closed two-manifold B-Rep. */
extern BREP_EXPORT bool
brep_orient_faces(ON_Brep &brep);

/**
 * Stitch, orient, derive tolerances and flags, and validate an assembled
 * B-Rep.  The return value reports whether the resulting B-Rep is valid;
 * solidity and incomplete topology are reported separately in @p result.
 */
extern BREP_EXPORT bool
brep_assemble(ON_Brep &brep, double tolerance,
	brep_assembly_result *result = NULL);

}
#endif

__END_DECLS

#endif /* BREP_ASSEMBLY_H */
