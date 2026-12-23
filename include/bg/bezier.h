/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#ifndef BG_BEZIER_H
#define BG_BEZIER_H

#include "common.h"
#include <stddef.h>
#include "bg/defines.h"

__BEGIN_DECLS

/** Four endpoint pairs, two endpoint roots and one proper crossing. */
enum { BG_CONIC_MAX_CONTACTS = 7 };

struct bg_conic_contacts {
    size_t count;
    double parameters[BG_CONIC_MAX_CONTACTS][2];
};

/**
 * Try to enumerate contacts between a rational quadratic Bezier arc and
 * another quadratic or linear Bezier arc in two dimensions.
 *
 * Controls are homogeneous (x, y, w), with finite coordinates and positive
 * weights. The first arc uses three controls. The second uses two or three
 * according to second_degree. Returned parameter pairs refer to [0, 1] on
 * each supplied arc. Tolerance is a finite, positive geometric distance.
 *
 * Exact coefficient signs and interval bounds certify at most one proper
 * crossing. Tangencies, multiple interior roots, unresolved endpoint roots
 * and unsafe numeric ranges decline this path so a general intersection
 * solver may be used.
 * Endpoint pairs within tolerance are included in a successful result.
 *
 * Return 1 for a complete contact set within tolerance, or 0 when the
 * contacts cannot be certified. On 0, contacts is unchanged. The routine
 * also declines when the current rounding mode is not round-to-nearest.
 */
BG_EXPORT extern int
bg_bezier2d_conic_intersect(struct bg_conic_contacts *contacts,
    const double first[3][3],
    const double second[3][3],
    int second_degree,
    double tolerance);

__END_DECLS

#endif /* BG_BEZIER_H */
