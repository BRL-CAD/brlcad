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


inline ON_Surface::ISO
opposite_boolean_seam(const ON_Surface &surface, ON_Surface::ISO side)
{
    if ((side == ON_Surface::W_iso || side == ON_Surface::E_iso) && surface.IsClosed(0))
	return side == ON_Surface::W_iso ? ON_Surface::E_iso : ON_Surface::W_iso;
    if ((side == ON_Surface::S_iso || side == ON_Surface::N_iso) && surface.IsClosed(1))
	return side == ON_Surface::S_iso ? ON_Surface::N_iso : ON_Surface::S_iso;
    return ON_Surface::not_iso;
}


inline bool
opposite_boolean_seam_trims(const ON_BrepTrim &first, const ON_BrepTrim &second)
{
    const ON_Surface *surface = first.SurfaceOf();
    if (!surface || first.m_li != second.m_li)
	return false;

    return second.m_iso != ON_Surface::not_iso &&
	opposite_boolean_seam(*surface, first.m_iso) == second.m_iso;
}


inline bool
boolean_domain_side(ON_Surface::ISO iso)
{
    return iso == ON_Surface::W_iso || iso == ON_Surface::E_iso ||
	iso == ON_Surface::S_iso || iso == ON_Surface::N_iso;
}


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
