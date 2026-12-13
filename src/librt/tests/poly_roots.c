/*                       P O L Y _ R O O T S . C
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License version 2.1 as published by the Free Software Foundation.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */

#include "common.h"

#include "bu/app.h"
#include "bu/log.h"
#include "raytrace.h"


int
main(int UNUSED(argc), char **argv)
{
    bu_setprogname(argv[0]);

    /* For (x - 1)^6 the two terms under Laguerre's square root
     * cancel.  The step from zero goes straight to the repeated
     * root, where both the polynomial and its derivative vanish. */
    bn_poly_t polynomial = {
	BN_POLY_MAGIC, 6, {1.0, -6.0, 15.0, -20.0, 15.0, -6.0, 1.0}
    };
    const int degree = (int)polynomial.dgr;
    bn_complex_t roots[BN_MAX_POLY_DEGREE];
    int count = rt_poly_roots(&polynomial, roots, "repeated root");
    if (count != degree) {
	bu_log("Expected %d roots, found %d\n", degree, count);
	return 1;
    }
    for (int i = 0; i < count; ++i) {
	if (!NEAR_EQUAL(roots[i].re, 1.0, RT_ROOT_TOL) ||
	    !NEAR_ZERO(roots[i].im, RT_ROOT_TOL))
	{
	    bu_log("Root %d was %.17g + %.17g i, expected 1\n",
		i, roots[i].re, roots[i].im);
	    return 1;
	}
    }
    return 0;
}
