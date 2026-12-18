/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#ifndef LIBBREP_BOOLEAN_ASSEMBLY_H
#define LIBBREP_BOOLEAN_ASSEMBLY_H

#include "common.h"
#include "brep.h"


// Two independent approximations of a shared boundary may consume
// the full distance budget. Proximity alone cannot establish that
// topology when deciding which sides to merge.
enum class BooleanCurveMatch { Coincidence, SharedBoundary };

bool boolean_curves_match(const ON_Curve &first, const ON_Curve &second,
    double tolerance, BooleanCurveMatch match, bool *reversed = nullptr);


// Compare both uses in the direction of the first model edge. A
// reversed second curve changes the sense of its trim on attachment.
inline bool
boolean_opposite_trim_senses(const ON_BrepTrim &first,
    const ON_BrepTrim &second, bool reversed)
{
    const ON_BrepFace *a = first.Face();
    const ON_BrepFace *b = second.Face();
    if (!a || !b)
	return false;
    const bool first_sense = first.m_bRev3d != a->m_bRev;
    const bool second_sense = second.m_bRev3d != b->m_bRev;
    return first_sense != (second_sense != reversed);
}


BREP_EXPORT int brep_stitch_oriented_edges(ON_Brep &brep, double tolerance,
    brep_assembly_result *result);

#endif
