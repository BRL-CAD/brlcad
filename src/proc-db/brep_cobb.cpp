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
/** @file proc-db/brep_cobb.cpp
 *
 * Creates a Cobb NURBS sphere with cube topology, per
 *
 * J.E. Cobb, “Tiling the Sphere with Rational Bezier Patches,”
 *    Tech. Report TR UUCS-88-009, Computer Science Dept.,
 *    Univ. of Utah, Salt Lake City, 1988.
 */

#include "common.h"

#include <vector>

#include "bio.h"
#include "bu/app.h"
#include "wdb.h"


ON_BezierSurface *
ON_CobbSphereFace(double rotation_x, double rotation_z)
{
    ON_3dVector rotation_x_axis(1, 0, 0);
    ON_3dVector rotation_z_axis(0, 0, 1);
    ON_3dVector rotation_center(0, 0, 0);
    double rot_x = rotation_x * ON_PI/180.0;
    double rot_z = rotation_z * ON_PI/180.0;

    double t = sqrt(3.0);
    double d = sqrt(2.0);
    ON_4dPoint cv;
    ON_BezierSurface *p1 = new ON_BezierSurface(3, true, 5, 5);
    p1->ReserveCVCapacity(100);

    cv.x = 4.0*(1.0-t);
    cv.y = 4.0*(1.0-t);
    cv.z = 4.0*(1.0-t);
    cv.w = 4.0*(3.0-t);
    p1->SetCV(0,0,cv);


    cv.x = -d;
    cv.y = d * (t - 4.0);
    cv.z = d * (t - 4.0);
    cv.w = d * (3.0*t - 2.0);
    p1->SetCV(0,1,cv);

    cv.x = 0.0;
    cv.y = 4.0*(1.0-2.0*t)/3.0;
    cv.z = 4.0*(1.0-2.0*t)/3.0;
    cv.w = 4.0*(5.0-t)/3.0;
    p1->SetCV(0,2,cv);

    cv.x = d;
    cv.y = d * (t - 4.0);
    cv.z = d * (t - 4.0);
    cv.w = d * (3*t - 2.0);
    p1->SetCV(0,3,cv);

    cv.x = 4.0*(t - 1.0);
    cv.y = 4.0*(1.0-t);
    cv.z = 4.0*(1.0-t);
    cv.w = 4.0*(3.0-t);
    p1->SetCV(0,4,cv);

    cv.x = d*(t - 4.0);
    cv.y = -d;
    cv.z = d*(t-4.0);
    cv.w = d*(3.0*t-2.0);
    p1->SetCV(1,0,cv);

    cv.x = (2.0-3.0*t)/2.0;
    cv.y = (2.0-3.0*t)/2.0;
    cv.z = -(t+6.0)/2.0;
    cv.w = (t+6.0)/2.0;
    p1->SetCV(1,1,cv);

    cv.x = 0.0;
    cv.y = d*(2.0*t-7.0)/3.0;
    cv.z = -5.0*sqrt(6.0)/3.0;
    cv.w = d*(t+6.0)/3.0;
    p1->SetCV(1,2,cv);

    cv.x = (3.0*t-2.0)/2.0;
    cv.y = (2.0-3.0*t)/2.0;
    cv.z = -(t+6.0)/2.0;
    cv.w = (t+6.0)/2.0;
    p1->SetCV(1,3,cv);

    cv.x = d*(4.0-t);
    cv.y = -d;
    cv.z = d*(t-4.0);
    cv.w = d*(3.0*t-2.0);
    p1->SetCV(1,4,cv);

    cv.x = 4.0*(1.0-2*t)/3.0;
    cv.y = 0.0;
    cv.z = 4.0*(1.0-2*t)/3.0;
    cv.w = 4.0*(5.0-t)/3.0;
    p1->SetCV(2,0,cv);

    cv.x = d*(2.0*t-7.0)/3.0;
    cv.y = 0.0;
    cv.z = -5.0*sqrt(6.0)/3.0;
    cv.w = d*(t+6.0)/3.0;
    p1->SetCV(2,1,cv);

    cv.x = 0.0;
    cv.y = 0.0;
    cv.z = 4.0*(t-5.0)/3.0;
    cv.w = 4.0*(5.0*t-1.0)/9.0;
    p1->SetCV(2,2,cv);

    cv.x = -d*(2*t-7.0)/3.0;
    cv.y = 0.0;
    cv.z = -5.0*sqrt(6.0)/3.0;
    cv.w = d*(t+6.0)/3.0;
    p1->SetCV(2,3,cv);

    cv.x = -4.0*(1.0-2.0*t)/3.0;
    cv.y = 0.0;
    cv.z = 4.0*(1.0-2.0*t)/3.0;
    cv.w = 4.0*(5.0-t)/3.0;
    p1->SetCV(2,4,cv);

    cv.x = d*(t-4.0);
    cv.y = d;
    cv.z = d*(t-4.0);
    cv.w = d*(3.0*t-2);
    p1->SetCV(3,0,cv);

    cv.x = (2.0-3.0*t)/2.0;
    cv.y = -(2.0-3.0*t)/2.0;
    cv.z = -(t+6.0)/2.0;
    cv.w = (t+6.0)/2.0;
    p1->SetCV(3,1,cv);

    cv.x = 0.0;
    cv.y = -d*(2.0*t-7.0)/3.0;
    cv.z = -5.0*sqrt(6.0)/3.0;
    cv.w = d*(t+6.0)/3.0;
    p1->SetCV(3,2,cv);

    cv.x = (3.0*t-2.0)/2.0;
    cv.y = -(2.0-3.0*t)/2.0;
    cv.z = -(t+6.0)/2.0;
    cv.w = (t+6.0)/2.0;
    p1->SetCV(3,3,cv);

    cv.x = d*(4.0-t);
    cv.y = d;
    cv.z = d*(t-4.0);
    cv.w = d*(3.0*t-2.0);
    p1->SetCV(3,4,cv);

    cv.x = 4.0*(1.0-t);
    cv.y = -4.0*(1.0-t);
    cv.z = 4.0*(1.0-t);
    cv.w = 4.0*(3.0-t);
    p1->SetCV(4,0,cv);

    cv.x = -d;
    cv.y = -d*(t-4.0);
    cv.z = d*(t-4.0);
    cv.w = d*(3.0*t-2.0);
    p1->SetCV(4,1,cv);

    cv.x = 0.0;
    cv.y = -4.0*(1.0-2.0*t)/3.0;
    cv.z = 4.0*(1.0-2.0*t)/3.0;
    cv.w = 4.0*(5.0-t)/3.0;
    p1->SetCV(4,2,cv);

    cv.x = d;
    cv.y = -d*(t-4.0);
    cv.z = d*(t-4.0);
    cv.w = d*(3.0*t-2.0);
    p1->SetCV(4,3,cv);

    cv.x = 4.0*(t-1.0);
    cv.y = -4.0*(1.0-t);
    cv.z = 4.0*(1.0-t);
    cv.w = 4.0*(3.0-t);
    p1->SetCV(4,4,cv);

    p1->Rotate(rot_x, rotation_x_axis, rotation_center);
    p1->Rotate(rot_z, rotation_z_axis, rotation_center);

    return p1;
}

/* Stitch coincident vertices and mated boundary edges across the 6 Cobb
 * patches so the resulting B-Rep is a true closed manifold solid (6 faces,
 * 12 edges, 8 vertices) rather than 6 disconnected plates. */
static void
stitch_cobb_patches(ON_Brep &b)
{
    constexpr double tol = 1.0e-5;

    /* 1. Merge coincident vertices. */
    std::vector<int> vmap(static_cast<size_t>(b.m_V.Count()), -1);
    for (int i = 0; i < b.m_V.Count(); ++i) {
	if (vmap[static_cast<size_t>(i)] >= 0)
	    continue;
	vmap[static_cast<size_t>(i)] = i;
	for (int j = i + 1; j < b.m_V.Count(); ++j) {
	    if (vmap[static_cast<size_t>(j)] >= 0)
		continue;
	    if (b.m_V[i].point.DistanceTo(b.m_V[j].point) <= tol)
		vmap[static_cast<size_t>(j)] = i;
	}
    }
    for (int ei = 0; ei < b.m_E.Count(); ++ei) {
	ON_BrepEdge &e = b.m_E[ei];
	for (int k = 0; k < 2; ++k) {
	    const int old_v = e.m_vi[k];
	    const int new_v = vmap[static_cast<size_t>(old_v)];
	    if (new_v != old_v) {
		e.m_vi[k] = new_v;
		b.m_V[new_v].m_ei.Append(ei);
	    }
	}
    }
    for (int ti = 0; ti < b.m_T.Count(); ++ti) {
	ON_BrepTrim &tr = b.m_T[ti];
	tr.m_vi[0] = vmap[static_cast<size_t>(tr.m_vi[0])];
	tr.m_vi[1] = vmap[static_cast<size_t>(tr.m_vi[1])];
    }
    for (int vi = 0; vi < b.m_V.Count(); ++vi) {
	if (vmap[static_cast<size_t>(vi)] != vi) {
	    b.m_V[vi].m_ei.Empty();
	    b.m_V[vi].m_vertex_index = -1;
	}
    }

    /* 2. Merge coincident naked edges into mated edges. */
    for (int i = 0; i < b.m_E.Count(); ++i) {
	ON_BrepEdge &eA = b.m_E[i];
	if (eA.m_edge_index == -1 || eA.m_ti.Count() != 1)
	    continue;
	const ON_3dPoint a0 = eA.PointAtStart();
	const ON_3dPoint a1 = eA.PointAtEnd();
	const ON_3dPoint am = eA.PointAt(eA.Domain().Mid());

	for (int j = i + 1; j < b.m_E.Count(); ++j) {
	    ON_BrepEdge &eB = b.m_E[j];
	    if (eB.m_edge_index == -1 || eB.m_ti.Count() != 1)
		continue;
	    const ON_3dPoint b0 = eB.PointAtStart();
	    const ON_3dPoint b1 = eB.PointAtEnd();
	    const ON_3dPoint bm = eB.PointAt(eB.Domain().Mid());
	    if (am.DistanceTo(bm) > tol)
		continue;

	    const bool same_dir = (a0.DistanceTo(b0) <= tol && a1.DistanceTo(b1) <= tol);
	    const bool opp_dir  = (a0.DistanceTo(b1) <= tol && a1.DistanceTo(b0) <= tol);
	    if (!same_dir && !opp_dir)
		continue;

	    const int tiB = eB.m_ti[0];
	    ON_BrepTrim &tB = b.m_T[tiB];
	    tB.m_ei = i;
	    if (opp_dir)
		tB.m_bRev3d = tB.m_bRev3d ? 0 : 1;
	    tB.m_type = ON_BrepTrim::mated;
	    b.m_T[eA.m_ti[0]].m_type = ON_BrepTrim::mated;
	    eA.m_ti.Append(tiB);

	    /* Detach deleted edge j from its endpoint vertices. */
	    for (int k = 0; k < 2; ++k) {
		ON_BrepVertex &v = b.m_V[eB.m_vi[k]];
		for (int m = v.m_ei.Count() - 1; m >= 0; --m) {
		    if (v.m_ei[m] == j)
			v.m_ei.Remove(m);
		}
	    }
	    eB.m_ti.Empty();
	    eB.m_edge_index = -1;
	    break;
	}
    }

    b.Standardize();
    b.Compact();
    b.CullUnused3dCurves();
    b.SetTrimIsoFlags();
    b.SetTrimBoundingBoxes(false);

    /* Ensure outward solid orientation. */
    if (b.SolidOrientation() == -1)
	b.Flip();
}

ON_Brep *
Cobb_Sphere(double UNUSED(radius), ON_3dPoint *UNUSED(origin))
{
    ON_Brep *b = ON_Brep::New();

    // Patch 1 of 6
    ON_BezierSurface *b1 = ON_CobbSphereFace(0, 0);
    ON_NurbsSurface *p1_nurb = ON_NurbsSurface::New();
    b1->GetNurbForm(*p1_nurb);
    b->NewFace(*p1_nurb);
    delete b1;

    // Patch 2 of 6
    ON_BezierSurface *b2 = ON_CobbSphereFace(90, 0);
    ON_NurbsSurface *p2_nurb = ON_NurbsSurface::New();
    b2->GetNurbForm(*p2_nurb);
    b->NewFace(*p2_nurb);
    delete b2;

    // Patch 3 of 6
    ON_BezierSurface *b3 = ON_CobbSphereFace(180, 0);
    ON_NurbsSurface *p3_nurb = ON_NurbsSurface::New();
    b3->GetNurbForm(*p3_nurb);
    b->NewFace(*p3_nurb);
    delete b3;

    // Patch 4 of 6
    ON_BezierSurface *b4 = ON_CobbSphereFace(270, 0);
    ON_NurbsSurface *p4_nurb = ON_NurbsSurface::New();
    b4->GetNurbForm(*p4_nurb);
    b->NewFace(*p4_nurb);
    delete b4;

    // Patch 5 of 6
    ON_BezierSurface *b5 = ON_CobbSphereFace(90, 90);
    ON_NurbsSurface *p5_nurb = ON_NurbsSurface::New();
    b5->GetNurbForm(*p5_nurb);
    b->NewFace(*p5_nurb);
    delete b5;

    // Patch 6 of 6
    ON_BezierSurface *b6 = ON_CobbSphereFace(90, 270);
    ON_NurbsSurface *p6_nurb = ON_NurbsSurface::New();
    b6->GetNurbForm(*p6_nurb);
    b->NewFace(*p6_nurb);
    delete b6;

    stitch_cobb_patches(*b);

    return b;
}

int
main(int argc, char** argv)
{
    struct rt_wdb* outfp;
    ON_Brep* brep;
    ON_TextLog error_log;
    ON_3dPoint origin(0.0,0.0,0.0);
    const char* id_name = "B-Rep Cobb Sphere";
    const char* geom_name = "cobb.s";
    const char* db_name = "brep_cobb.g";

    bu_setprogname(argv[0]);

    if (argc > 1) {
	if (BU_STR_EQUAL(argv[1], "-h") || BU_STR_EQUAL(argv[1], "-?")) {
	    bu_log("Usage: %s [output.g]\n", argv[0]);
	    return 0;
	}
	db_name = argv[1];
    }
    if (argc > 2) {
	bu_log("Usage: %s [output.g]\n", argv[0]);
	return 1;
    }

    ON::Begin();

    /* export brep to file */
    bu_log("Writing a Cobb unit sphere b-rep to %s...\n", db_name);
    outfp = wdb_fopen(db_name);
    if (!outfp) {
	bu_log("ERROR: unable to open %s for writing\n", db_name);
	ON::End();
	return 1;
    }
    mk_id(outfp, id_name);


    brep = Cobb_Sphere(1, &origin);
    mk_brep(outfp, geom_name, (void *)brep);

    //mk_comb1(outfp, "cube.r", geom_name, 1);
    unsigned char rgb[] = {50, 255, 50};
    mk_region1(outfp, "cobb.r", geom_name, "plastic", "", rgb);

    db_close(outfp->dbip);
    delete brep;

    ON::End();

    return 0;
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
