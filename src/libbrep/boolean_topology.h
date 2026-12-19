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

void boolean_start_topology(ON_Brep &, const ON_Brep &, const ON_Brep &);
void boolean_copy_component_topology(ON_Brep &, const ON_Brep &);
void boolean_record_trim(ON_BrepTrim &, const BooleanTrimOrigin &, const ON_BrepTrim *, const ON_Interval &);
int boolean_topology_key(const ON_Brep &);

#endif
