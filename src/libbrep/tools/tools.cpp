/*          L I B B R E P _ B R E P _ T O O L S . C P P
 * BRL-CAD
 *
 * Copyright (c) 2013-2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This library is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */
/** @file libbrep_brep_tools.cpp
 *
 * Utility routines for working with geometry.
 */

#include "common.h"

/* interface header */
#include "tools.h"

/* system implementation headers */
#include <vector>
#include <iostream>

/* library implementation headers */
#include "brep/util.h"


bool ON_NearZero(double val, double epsilon) {
    return (val > -epsilon) && (val < epsilon);
}


double ON_Curve_Get_Tangent(int direction, const ON_Curve* curve, double min, double max, double zero_tol) {
    if (ON_NearZero(curve->TangentAt(max)[direction], zero_tol))
	return max;
    const double start = curve->TangentAt(min)[direction];
    if (ON_NearZero(start, zero_tol))
	return min;

    while ((max - min) > zero_tol) {
	const double mid = min + (max - min) * 0.5;
	if (!(mid > min && mid < max))
	    break;
	const double tangent = curve->TangentAt(mid)[direction];
	if (ON_NearZero(tangent, zero_tol))
	    return mid;
	if ((tangent < 0.0) == (start < 0.0))
	    min = mid;
	else
	    max = mid;
    }
    return min;
}


double ON_Curve_Get_Horizontal_Tangent(const ON_Curve* curve, double min, double max, double zero_tol) {
    return ON_Curve_Get_Tangent(Y, curve, min, max, zero_tol);
}


double ON_Curve_Get_Vertical_Tangent(const ON_Curve* curve, double min, double max, double zero_tol) {
    return ON_Curve_Get_Tangent(X, curve, min, max, zero_tol);
}


int ON_Curve_Has_Tangent(const ON_Curve* curve, double ct_min, double ct_max, double t_tol) {
    const ON_3dVector start = curve->TangentAt(ct_min);
    const ON_3dVector end = curve->TangentAt(ct_max);
    const bool x_changed = (start.x < 0.0) != (end.x < 0.0);
    const bool y_changed = (start.y < 0.0) != (end.y < 0.0);
    if (x_changed && y_changed)
	return 3;

    // A sign change in one coordinate can hide two turns in the other.
    // If both end tangents point against the chord, the curve must turn
    // back along that axis.  Subdivide before searching for a single root.
    const ON_3dVector chord = curve->PointAt(ct_max) - curve->PointAt(ct_min);
    for (int axis = X; axis <= Y; ++axis) {
	if (ON_NearZero(chord[axis], t_tol))
	    continue;
	const bool decreasing = chord[axis] < 0.0;
	if ((start[axis] < 0.0) != decreasing && (end[axis] < 0.0) != decreasing)
	    return 3;
    }
    if (x_changed)
	return 1;
    if (y_changed)
	return 2;
    return 0;
}


static double
find_next_point(const ON_Curve* crv, double startdomval, double increment, double tolerance, int stepcount)
{
    double inc = increment;
    if (startdomval + increment > 1.0) inc = 1.0 - startdomval;
    ON_Interval dom = crv->Domain();
    ON_3dPoint prev_pt = crv->PointAt(dom.ParameterAt(startdomval));
    ON_3dPoint next_pt = crv->PointAt(dom.ParameterAt(startdomval + inc));
    if (prev_pt.DistanceTo(next_pt) > tolerance) {
	stepcount++;
	inc = inc / 2;
	return find_next_point(crv, startdomval, inc, tolerance, stepcount);
    } else {
	if (stepcount > 5) return 0.0;
	return startdomval + inc;
    }
}


int ON_Curve_PolyLine_Approx(ON_Polyline *polyline, const ON_Curve *curve, double tol)
{
    ON_3dPointArray pnts;
    if (!curve || !polyline) return 0;
    if (curve->IsLinear()) {
	ON_Interval dom = curve->Domain();
	ON_3dPoint p1 = curve->PointAt(dom.ParameterAt(0.0));
	ON_3dPoint p2 = curve->PointAt(dom.ParameterAt(1.0));
	pnts.Append(p1);
	pnts.Append(p2);
	(*polyline) = ON_Polyline(pnts);
	return 2;
    } else {
	ON_Interval dom = curve->Domain();

	double domainval = 0.0;
	double olddomainval = 1.0;
	int crudestep = 0;
	// Insert first point.
	ON_3dPoint p = curve->PointAt(dom.ParameterAt(domainval));
	pnts.Append(p);

	/* Dynamic sampling approach - start with an initial guess
	 * for the next point of one tenth of the domain length
	 * further down the domain from the previous value.  Set a
	 * maximum physical distance between points of 100 times
	 * the model tolerance.  Reduce the increment until the
	 * tolerance is satisfied, then add the point and use it
	 * as the starting point for the next calculation until
	 * the whole domain is finished.  Perhaps it would be more
	 * ideal to base the tolerance on some fraction of the
	 * curve bounding box dimensions?
	 */

	while (domainval < 1.0 && crudestep <= 100) {
	    olddomainval = domainval;
	    if (crudestep == 0)
		domainval = find_next_point(curve, domainval, 0.1, tol * 100, 0);
	    if (crudestep >= 1 || ZERO(domainval)) {
		crudestep++;
		domainval = olddomainval + (1.0 - olddomainval) / 100 * crudestep;
	    }
	    p = curve->PointAt(dom.ParameterAt(domainval));
	    pnts.Append(p);
	}
	(*polyline) = ON_Polyline(pnts);
	return pnts.Count();
    }
    return 0;
}


bool ON_Surface_IsFlat(const ON_Plane frames[9], double f_tol)
{
    double Ndot=1.0;

    for (int i=0; i<8; i++) {
	for (int j=i+1; j<9; j++) {
	    if ((Ndot = Ndot * frames[i].zaxis * frames[j].zaxis) < f_tol) {
		return false;
	    }
	}
    }

    return true;
}


bool ON_Surface_IsFlat_U(const ON_Plane frames[9], double f_tol)
{
    // check surface normals in U direction
    double Ndot = 1.0;
    if ((Ndot=frames[0].zaxis * frames[1].zaxis) < f_tol) {
	return false;
    } else if ((Ndot=Ndot * frames[2].zaxis * frames[3].zaxis) < f_tol) {
	return false;
    } else if ((Ndot=Ndot * frames[5].zaxis * frames[7].zaxis) < f_tol) {
	return false;
    } else if ((Ndot * frames[6].zaxis * frames[8].zaxis) < f_tol) {
	return false;
    }

    // check for U twist within plane
    double Xdot = 1.0;
    if ((Xdot=frames[0].xaxis * frames[1].xaxis) < f_tol) {
	return false;
    } else if ((Xdot=Xdot * frames[2].xaxis * frames[3].xaxis) < f_tol) {
	return false;
    } else if ((Xdot=Xdot * frames[5].xaxis * frames[7].xaxis) < f_tol) {
	return false;
    } else if ((Xdot * frames[6].xaxis * frames[8].xaxis) < f_tol) {
	return false;
    }

    return true;
}


bool ON_Surface_IsFlat_V(const ON_Plane frames[9], double f_tol)
{
    // check surface normals in V direction
    double Ndot = 1.0;
    if ((Ndot=frames[0].zaxis * frames[3].zaxis) < f_tol) {
	return false;
    } else if ((Ndot=Ndot * frames[1].zaxis * frames[2].zaxis) < f_tol) {
	return false;
    } else if ((Ndot=Ndot * frames[5].zaxis * frames[6].zaxis) < f_tol) {
	return false;
    } else if ((Ndot * frames[7].zaxis * frames[8].zaxis) < f_tol) {
	return false;
    }

    // check for V twist within plane
    double Xdot = 1.0;
    if ((Xdot=frames[0].xaxis * frames[3].xaxis) < f_tol) {
	return false;
    } else if ((Xdot=Xdot * frames[1].xaxis * frames[2].xaxis) < f_tol) {
	return false;
    } else if ((Xdot=Xdot * frames[5].xaxis * frames[6].xaxis) < f_tol) {
	return false;
    } else if ((Xdot * frames[7].xaxis * frames[8].xaxis) < f_tol) {
	return false;
    }

    return true;
}


bool ON_Surface_IsStraight(const ON_Plane frames[9], double s_tol)
{
    double Xdot=1.0;

    for (int i=0; i<8; i++) {
	for (int j=i+1; j<9; j++) {
	    if ((Xdot = Xdot * frames[0].xaxis * frames[1].xaxis) < s_tol) {
		return false;
	    }
	}
    }

    return true;
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
