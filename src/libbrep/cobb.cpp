/*                   B R E P _ C O B B . C P P
 * BRL-CAD
 *
 * Copyright (c) 2013-2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * Based off of code from Ayam:
 *
 * This software is copyrighted (c) 1998-2012 by
 * Randolf Schultz (randolf.schultz@gmail.com).
 * All rights reserved.
 *
 * The author hereby grants permission to use, copy, modify, distribute,
 * and license this software and its documentation for any purpose, provided
 * that existing copyright notices are retained in all copies and that this
 * notice is included verbatim in any distributions. No written agreement,
 * license, or royalty fee is required for any of the authorized uses.
 * Modifications to this software may be copyrighted by their authors
 * and need not follow the licensing terms described here, provided that
 * the new terms are clearly indicated on the first page of each file where
 * they apply.
 *
 * IN NO EVENT SHALL THE AUTHOR OR DISTRIBUTORS BE LIABLE TO ANY PARTY
 * FOR DIRECT, INDIRECT, SPECIAL, INCIDENTAL, OR CONSEQUENTIAL DAMAGES
 * ARISING OUT OF THE USE OF THIS SOFTWARE, ITS DOCUMENTATION, OR ANY
 * DERIVATIVES THEREOF, EVEN IF THE AUTHOR HAS BEEN ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 *
 * THE AUTHOR AND DISTRIBUTORS SPECIFICALLY DISCLAIM ANY WARRANTIES,
 * INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE, AND NON-INFRINGEMENT.  THIS SOFTWARE
 * IS PROVIDED ON AN "AS IS" BASIS, AND THE AUTHOR AND DISTRIBUTORS HAVE
 * NO OBLIGATION TO PROVIDE MAINTENANCE, SUPPORT, UPDATES, ENHANCEMENTS, OR
 * MODIFICATIONS.
 */
/** @file libbrep/cobb.cpp
 *
 * Creates a Cobb NURBS sphere with cube topology, per
 *
 * J.E. Cobb, “Tiling the Sphere with Rational Bezier Patches,”
 *    Tech. Report TR UUCS-88-009, Computer Science Dept.,
 *    Univ. of Utah, Salt Lake City, 1988.
 */

#include "common.h"

#include "brep/refine.h"

static bool
cobb_face(ON_Brep &b, double rotation_x, double rotation_z)
{
    ON_3dVector rotation_x_axis(1, 0, 0);
    ON_3dVector rotation_z_axis(0, 0, 1);
    ON_3dVector rotation_center(0, 0, 0);
    double rot_x = rotation_x * ON_PI/180.0;
    double rot_z = rotation_z * ON_PI/180.0;

    double t = sqrt(3.0);
    double d = sqrt(2.0);
    ON_4dPoint cv;
    ON_BezierSurface patch(3, true, 5, 5);

    cv.x = 4.0*(1.0-t);
    cv.y = 4.0*(1.0-t);
    cv.z = 4.0*(1.0-t);
    cv.w = 4.0*(3.0-t);
    patch.SetCV(0,0,cv);


    cv.x = -d;
    cv.y = d * (t - 4.0);
    cv.z = d * (t - 4.0);
    cv.w = d * (3.0*t - 2.0);
    patch.SetCV(0,1,cv);

    cv.x = 0.0;
    cv.y = 4.0*(1.0-2.0*t)/3.0;
    cv.z = 4.0*(1.0-2.0*t)/3.0;
    cv.w = 4.0*(5.0-t)/3.0;
    patch.SetCV(0,2,cv);

    cv.x = d;
    cv.y = d * (t - 4.0);
    cv.z = d * (t - 4.0);
    cv.w = d * (3*t - 2.0);
    patch.SetCV(0,3,cv);

    cv.x = 4.0*(t - 1.0);
    cv.y = 4.0*(1.0-t);
    cv.z = 4.0*(1.0-t);
    cv.w = 4.0*(3.0-t);
    patch.SetCV(0,4,cv);

    cv.x = d*(t - 4.0);
    cv.y = -d;
    cv.z = d*(t-4.0);
    cv.w = d*(3.0*t-2.0);
    patch.SetCV(1,0,cv);

    cv.x = (2.0-3.0*t)/2.0;
    cv.y = (2.0-3.0*t)/2.0;
    cv.z = -(t+6.0)/2.0;
    cv.w = (t+6.0)/2.0;
    patch.SetCV(1,1,cv);

    cv.x = 0.0;
    cv.y = d*(2.0*t-7.0)/3.0;
    cv.z = -5.0*sqrt(6.0)/3.0;
    cv.w = d*(t+6.0)/3.0;
    patch.SetCV(1,2,cv);

    cv.x = (3.0*t-2.0)/2.0;
    cv.y = (2.0-3.0*t)/2.0;
    cv.z = -(t+6.0)/2.0;
    cv.w = (t+6.0)/2.0;
    patch.SetCV(1,3,cv);

    cv.x = d*(4.0-t);
    cv.y = -d;
    cv.z = d*(t-4.0);
    cv.w = d*(3.0*t-2.0);
    patch.SetCV(1,4,cv);

    cv.x = 4.0*(1.0-2*t)/3.0;
    cv.y = 0.0;
    cv.z = 4.0*(1.0-2*t)/3.0;
    cv.w = 4.0*(5.0-t)/3.0;
    patch.SetCV(2,0,cv);

    cv.x = d*(2.0*t-7.0)/3.0;
    cv.y = 0.0;
    cv.z = -5.0*sqrt(6.0)/3.0;
    cv.w = d*(t+6.0)/3.0;
    patch.SetCV(2,1,cv);

    cv.x = 0.0;
    cv.y = 0.0;
    cv.z = 4.0*(t-5.0)/3.0;
    cv.w = 4.0*(5.0*t-1.0)/9.0;
    patch.SetCV(2,2,cv);

    cv.x = -d*(2*t-7.0)/3.0;
    cv.y = 0.0;
    cv.z = -5.0*sqrt(6.0)/3.0;
    cv.w = d*(t+6.0)/3.0;
    patch.SetCV(2,3,cv);

    cv.x = -4.0*(1.0-2.0*t)/3.0;
    cv.y = 0.0;
    cv.z = 4.0*(1.0-2.0*t)/3.0;
    cv.w = 4.0*(5.0-t)/3.0;
    patch.SetCV(2,4,cv);

    cv.x = d*(t-4.0);
    cv.y = d;
    cv.z = d*(t-4.0);
    cv.w = d*(3.0*t-2);
    patch.SetCV(3,0,cv);

    cv.x = (2.0-3.0*t)/2.0;
    cv.y = -(2.0-3.0*t)/2.0;
    cv.z = -(t+6.0)/2.0;
    cv.w = (t+6.0)/2.0;
    patch.SetCV(3,1,cv);

    cv.x = 0.0;
    cv.y = -d*(2.0*t-7.0)/3.0;
    cv.z = -5.0*sqrt(6.0)/3.0;
    cv.w = d*(t+6.0)/3.0;
    patch.SetCV(3,2,cv);

    cv.x = (3.0*t-2.0)/2.0;
    cv.y = -(2.0-3.0*t)/2.0;
    cv.z = -(t+6.0)/2.0;
    cv.w = (t+6.0)/2.0;
    patch.SetCV(3,3,cv);

    cv.x = d*(4.0-t);
    cv.y = d;
    cv.z = d*(t-4.0);
    cv.w = d*(3.0*t-2.0);
    patch.SetCV(3,4,cv);

    cv.x = 4.0*(1.0-t);
    cv.y = -4.0*(1.0-t);
    cv.z = 4.0*(1.0-t);
    cv.w = 4.0*(3.0-t);
    patch.SetCV(4,0,cv);

    cv.x = -d;
    cv.y = -d*(t-4.0);
    cv.z = d*(t-4.0);
    cv.w = d*(3.0*t-2.0);
    patch.SetCV(4,1,cv);

    cv.x = 0.0;
    cv.y = -4.0*(1.0-2.0*t)/3.0;
    cv.z = 4.0*(1.0-2.0*t)/3.0;
    cv.w = 4.0*(5.0-t)/3.0;
    patch.SetCV(4,2,cv);

    cv.x = d;
    cv.y = -d*(t-4.0);
    cv.z = d*(t-4.0);
    cv.w = d*(3.0*t-2.0);
    patch.SetCV(4,3,cv);

    cv.x = 4.0*(t-1.0);
    cv.y = -4.0*(1.0-t);
    cv.z = 4.0*(1.0-t);
    cv.w = 4.0*(3.0-t);
    patch.SetCV(4,4,cv);

    ON_NurbsSurface surface;
    return patch.Rotate(rot_x, rotation_x_axis, rotation_center) &&
	patch.Rotate(rot_z, rotation_z_axis, rotation_center) &&
	patch.GetNurbForm(surface) && b.NewFace(surface);
}


bool
brep_cobb_sphere(ON_Brep &out, bool unsewn)
{
    ON_Brep b;
    for (int x : {0, 90, 180, 270})
	if (!cobb_face(b, x, 0))
	    return false;
    if (!cobb_face(b, 90, 90) || !cobb_face(b, 90, 270))
	return false;

    // The STEP matrix also exercises independent rational shells.
    if (unsewn) {
	b.Standardize();
	b.Compact();
	if (!b.IsValid())
	    return false;
	out = b;
	return true;
    }

    // Rotations of the same unit patch differ only by roundoff.
    brep_assembly_result report;
    if (!brep_assemble(b, ON_ZERO_TOLERANCE, &report) || !report.solid ||
	    !report.oriented || b.m_F.Count() != 6 || b.m_E.Count() != 12 || b.m_V.Count() != 8)
	return false;
    out = b;
    return true;
}


/*
 * Local Variables:
 * tab-width: 8
 * mode: C++
 * c-basic-offset: 4
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
