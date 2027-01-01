/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#ifndef LIBBREP_BOOLEAN_TOPOLOGY_H
#define LIBBREP_BOOLEAN_TOPOLOGY_H

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <vector>

#include "brep.h"

// Section spans can be reversed or extended. Preserve just the exact
// endpoints: reassociating (1-t)*a + t*b as a + t*(b-a) can move b by
// several ulps, enough to invalidate a subsequent trim.
inline double
boolean_span_parameter(const ON_Interval &domain, double t)
{
    if (std::fpclassify(t) == FP_ZERO)
	return domain[0];
    if (std::fpclassify(t - 1.0) == FP_ZERO)
	return domain[1];
    return domain.ParameterAt(t);
}


inline ON_Interval
boolean_subdomain(const ON_Interval &domain, const ON_Interval &span)
{
    return ON_Interval(boolean_span_parameter(domain, span[0]),
	boolean_span_parameter(domain, span[1]));
}


// The conversion owns the name space. Copies made for alternate evaluation
// orders must never issue the same name to two independently created cuts.
struct BooleanTopologyKeys {
    int next = 1;
};

using BooleanTopologyScope = std::shared_ptr<BooleanTopologyKeys>;

struct BooleanBoundaryJunction;

struct BooleanBoundaryJunctionUse {
    std::shared_ptr<const BooleanBoundaryJunction> junction;
    // Spatial curve, first trace, second trace. These are native
    // parameters, not interchangeable normalized fractions.
    std::array<double, 3> parameters = {{ON_UNSET_VALUE, ON_UNSET_VALUE, ON_UNSET_VALUE}};
};

// The two traces have independent native domains. Keeping their source
// curves with the spatial carrier lets a later repair distinguish an
// inherited fit from a newly introduced displacement. Copies of a B-Rep
// share this immutable record; it never points into a temporary operand.
struct BooleanBoundarySource {
    std::shared_ptr<const ON_Curve> model;
    std::array<std::shared_ptr<const ON_Curve>, 2> traces;
    std::array<int, 2> supports = {{0, 0}};
    std::array<double, 2> fit = {{ON_UNSET_VALUE, ON_UNSET_VALUE}};
    std::array<std::shared_ptr<const ON_Surface>, 2> surfaces;
    std::vector<BooleanBoundaryJunctionUse> junctions;
    ON_Xform to_world = ON_Xform::IdentityTransformation;
};

// A root on an input edge also has a native parameter on each of its
// incident trims. The owned source packet keeps those coordinates
// meaningful after the operand and its topology have been destroyed.
struct BooleanBoundaryJunction {
    int key = 0;
    ON_3dPoint point = ON_3dPoint::UnsetPoint;
    double precision = 0.0;
    std::shared_ptr<const BooleanBoundarySource> source;
    std::array<double, 3> parameters = {{ON_UNSET_VALUE, ON_UNSET_VALUE, ON_UNSET_VALUE}};
};

// A directed subinterval on an original edge or intersection. An origin
// identifies a construction, not a certificate of geometric coincidence.
struct BooleanTrimOrigin {
    int source = 0;
    bool section = false;
    bool trace_only = false;
    ON_Interval span = ON_Interval(0.0, 1.0);

    // Sewing can put trims with unrelated histories on one edge.
    // Preserve the immediate operand as well as the original source.
    // Parameters follow the input trim in model edge direction.
    int input_edge = 0;
    ON_Interval input_span = ON_Interval(0.0, 1.0);

    std::shared_ptr<const BooleanBoundarySource> boundary;
    int boundary_side = -1;
    ON_Interval trace_span;
};

BREP_EXPORT void brep_boolean_track(ON_Brep &, const BooleanTopologyScope &);
BREP_EXPORT void brep_boolean_forget(ON_Brep &);
BREP_EXPORT BooleanTrimOrigin brep_boolean_trim_origin(const ON_BrepTrim &);
BREP_EXPORT void brep_boolean_append(ON_Brep &, const ON_Brep &);
BREP_EXPORT void brep_boolean_flip_loop(ON_Brep &, ON_BrepLoop &);

// Normalize collapsed faces and point contacts together, in output units.
BREP_EXPORT void brep_boolean_normalize_union(ON_Brep &);

// Consolidate isolated inherited partitions only after the last cut.
BREP_EXPORT void brep_boolean_join_planar_partitions(ON_Brep &);

// Split a single straight trim at an existing vertex. Pairing the
// resulting intervals with their source uses belongs to the caller.
BREP_EXPORT bool brep_boolean_split_linear_trim(ON_Brep &, int, int);

void boolean_start_topology(ON_Brep &, const ON_Brep &, const ON_Brep &);
void boolean_copy_component_topology(ON_Brep &, const ON_Brep &);
void boolean_record_trim(ON_BrepTrim &, const BooleanTrimOrigin &, const ON_BrepTrim *, const ON_Interval &);
int boolean_topology_key(const ON_Brep &);

std::shared_ptr<const BooleanBoundarySource> boolean_boundary_source(const ON_BrepEdge &);
BREP_EXPORT bool brep_boolean_boundary_contract(const ON_Brep &, const char *);
BREP_EXPORT std::shared_ptr<const BooleanBoundaryJunction>
brep_boolean_boundary_junction(const BooleanTrimOrigin &, int);
BREP_EXPORT std::shared_ptr<const BooleanBoundaryJunction>
brep_boolean_boundary_junction(const BooleanBoundarySource &, int, double);
// An ambiguous native lookup is identified but has no unique junction.
// It must not fall through to an anonymous proximity match.
BREP_EXPORT std::shared_ptr<const BooleanBoundaryJunction>
brep_boolean_boundary_junction(const BooleanBoundarySource &, int, double, bool &);


// The product of the matrix one-norm and infinity-norm bounds the
// squared length expansion. Identity and uniform scale retain their
// exact bounds, without a model-size-dependent allowance.
inline double
boolean_boundary_frame_scale(const ON_Xform &frame)
{
    if (!frame.IsAffine())
	return 0.0;
    double rows = 0.0, columns = 0.0;
    for (int i = 0; i < 3; ++i) {
	double row = 0.0, column = 0.0;
	for (int j = 0; j < 3; ++j) {
	    row += std::fabs(frame[i][j]);
	    column += std::fabs(frame[j][i]);
	}
	rows = std::max(rows, row);
	columns = std::max(columns, column);
    }
    return std::sqrt(rows * columns);
}

// Guard normalized interval ends against roundoff from successive
// subdivisions. Geometric repair distances have no role in this test.
static constexpr double BOOLEAN_SPAN_ROUNDOFF = 256.0 * ON_EPSILON;


inline bool
same_boolean_input_interval(const BooleanTrimOrigin &a, const BooleanTrimOrigin &b, bool reverse)
{
    return a.input_edge > 0 && a.input_edge == b.input_edge && !a.trace_only && !b.trace_only &&
	std::fabs(a.input_span[0] - b.input_span[reverse]) <= BOOLEAN_SPAN_ROUNDOFF &&
	std::fabs(a.input_span[1] - b.input_span[!reverse]) <= BOOLEAN_SPAN_ROUNDOFF;
}


#endif
