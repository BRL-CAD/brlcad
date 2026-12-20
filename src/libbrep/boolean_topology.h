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

#include <cmath>
#include <memory>

#include "brep.h"

// The conversion owns the name space. Copies made for alternate evaluation
// orders must never issue the same name to two independently created cuts.
struct BooleanTopologyKeys {
    int next = 1;
};

using BooleanTopologyScope = std::shared_ptr<BooleanTopologyKeys>;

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
};

BREP_EXPORT void brep_boolean_track(ON_Brep &, const BooleanTopologyScope &);
BREP_EXPORT void brep_boolean_forget(ON_Brep &);
BREP_EXPORT BooleanTrimOrigin brep_boolean_trim_origin(const ON_BrepTrim &);
BREP_EXPORT void brep_boolean_append(ON_Brep &, const ON_Brep &);
BREP_EXPORT void brep_boolean_flip_loop(ON_Brep &, ON_BrepLoop &);

// Normalize collapsed faces and point contacts together, in output units.
BREP_EXPORT void brep_boolean_normalize_union(ON_Brep &);

// Split a single straight trim at an existing vertex. Pairing the
// resulting intervals with their source uses belongs to the caller.
BREP_EXPORT bool brep_boolean_split_linear_trim(ON_Brep &, int, int);

void boolean_start_topology(ON_Brep &, const ON_Brep &, const ON_Brep &);
void boolean_copy_component_topology(ON_Brep &, const ON_Brep &);
void boolean_record_trim(ON_BrepTrim &, const BooleanTrimOrigin &, const ON_BrepTrim *, const ON_Interval &);
int boolean_topology_key(const ON_Brep &);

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
