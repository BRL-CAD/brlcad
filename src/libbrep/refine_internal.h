/*                  R E F I N E _ I N T E R N A L . H
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */
#ifndef LIBBREP_REFINE_INTERNAL_H
#define LIBBREP_REFINE_INTERNAL_H

#include "common.h"
#include <array>
#include <limits>
#include "brep/opennurbs_fit.h"
#include "brep/refine.h"

namespace on_fit {

// For refinement immediately after ON_Brep::IsValid(). No edits may
// intervene. Manifold checks and validation of changed results stay here.
int simplify_valid_planar_patches(ON_Brep &brep, double tolerance,
	const std::vector<int> &protected_edges = {});

// Conservative coordinate roundoff for basis changes and projections.
constexpr double projection_roundoff = 256*std::numeric_limits<double>::epsilon();

// Degree-six Bernstein restriction of a row-major bicubic net
// to an affine UV triangle. Index by copies of vertices 1 and 2.
struct TriangleRestriction {
    static constexpr int total_degree = 6;
    static constexpr int row_count = (total_degree+1)*(total_degree+2)/2;
    struct Row {
	std::array<int,3> copies;
	std::array<double,16> weight{};

	double envelope(double bend) const
	{
	    const int i = copies[0], j = copies[1], k = copies[2];
	    return bend*(i*j+j*k+k*i)/(total_degree*(total_degree-1));
	}
    };
    std::array<Row,row_count> rows;
    explicit TriangleRestriction(const std::array<ON_2dPoint,3> &uv);
    static int index(int i, int j) { return (i+j)*(i+j+1)/2+i; }
};

struct RegionTriangle {
    std::array<int,3> vertex;
    std::array<int,3> neighbor;
    ON_3dVector normal;
    // Directed handle offsets from the straight edge, in vertex order.
    std::array<std::array<ON_3dVector,2>,3> offsets;
    double bend = 0;
};

bool simple_uv_loop(const std::vector<ON_2dPoint> &uv, size_t count);

using TriangleNet = std::array<ON_3dVector,TriangleRestriction::row_count>;

bool region_normal_cone(const TriangleNet &net, const ON_3dVector &axis,
	double cosine, double guard);

// A displacement constraint on one restricted Bernstein coefficient.
struct RegionLock {
    TriangleRestriction::Row row;
    ON_3dVector delta;
};

bool project_region(ON_NurbsSurface &surface, const std::vector<RegionLock> &locks, double guard);

bool join_regions(const std::vector<ON_3dPoint> &points,
	const std::vector<RegionTriangle> &mesh, double limit, double vertex_limit,
	double cosine, double guard, const std::vector<brep_surface_region> &regions,
	brep_region_joints &out);

bool grow_regions(const std::vector<ON_3dPoint> &points,
	const std::vector<RegionTriangle> &mesh, double limit, double vertex_limit,
	double crease, double guard, std::vector<brep_surface_region> &out,
	brep_region_joints *joints);

// Inward derivatives and the shared cubic run in the same direction.
// Test the entire interval against a limit on the unit normal chord.
bool bounded_join(const std::array<ON_3dPoint,4> &edge,
	const std::array<ON_3dVector,4> &left, const std::array<ON_3dVector,4> &right,
	double peak);

// Remove redundant knot copies from a fully split anchored grid.
// Bound roundoff by reinsertion against every original control.
bool compact_anchored_grid(const ON_NurbsSurface &grid, double guard,
	const std::vector<bool> &protected_u, ON_NurbsSurface &result, ON_NurbsSurface &full);

// Fully split, polynomial bicubic panels. Mask is zero on active
// spans, negative outside trims. Crease is a unit normal chord.
bool smooth_knot_grid(ON_NurbsSurface &s, const std::vector<double> &mask,
	double limit, double crease, double &cost);

// Rectangular clamped polynomial bicubics. A missing interval locks
// every control that can affect its tangent plane, including corners.
struct TangentArc {
    TangentSide side, opposite;
    const ON_NurbsSurface *neighbor;
};

struct TangentMove {
    int i, j;
    ON_3dVector shift;
};

using TangentArcs = std::vector<TangentArc>;
using TangentMoves = std::vector<TangentMove>;

// Test a lower-degree representation after the tangent fit. Keep
// the full UV partition and check all original span allowances.
bool reduce_tangent_grid(const ON_NurbsSurface &s, const TangentArcs &arcs,
	double prior, double budget, double sewing, ON_NurbsSurface &out);

// Solve all first interior rows against common planes sampled on
// paired knot intervals. Boundary rows are never variables.
bool tangent_rows(const ON_NurbsSurface &s, const TangentArcs &arcs,
	int minimum_sites, TangentMoves &moves);

bool tangents_improve(const ON_NurbsSurface &s, const ON_NurbsSurface &trial,
	const TangentArcs &arcs, bool allow_obtuse);

bool fit_chart_tangents(ON_NurbsSurface &s, const TangentArcs &arcs, const TangentMoves &moves,
	double &bound, double budget, double sewing);

// Positive crease requires a simple midpoint inserted in every
// cubic panel, to isolate changes from all other tangent planes.
bool fit_joint_tangents(ON_NurbsSurface &a, TangentSide first, double &bound_a,
	ON_NurbsSurface &b, TangentSide second, double &bound_b,
	double tolerance, double edge_tolerance, double crease);

}
#endif
