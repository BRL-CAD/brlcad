/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#ifndef LIBBREP_BOOLEAN_SHELL_H
#define LIBBREP_BOOLEAN_SHELL_H

#include "common.h"
#include "brep.h"

// False requires a separating projection of the complete control hulls.
bool brep_surface_control_hulls_may_intersect(const ON_Surface *a,
    const ON_Surface *b, double tolerance);

// Internal to libbrep and STEP shell planning. True certifies disjoint
// boundaries, including the case of one closed shell inside another.
// False includes inconclusive tests and exhausted subdivision budgets.
BREP_EXPORT bool brep_boolean_boundaries_separated(const ON_Brep &a,
    const ON_Brep &b);

#endif
