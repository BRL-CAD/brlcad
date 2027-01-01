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

#include "bio.h"
#include "bu/app.h"
#include "wdb.h"
#include "brep/refine.h"


int
main(int argc, char** argv)
{
    bool unsewn = false;
    const char* id_name = "B-Rep Cobb Sphere";
    const char* geom_name = "cobb.s";
    const char* db_name = "brep_cobb.g";

    bu_setprogname(argv[0]);

    int arg = 1;
    if (argc > arg && BU_STR_EQUAL(argv[arg], "--unsewn")) {
	unsewn = true;
	++arg;
    }
    if (argc > arg) {
	bool help = BU_STR_EQUAL(argv[arg], "-h") || BU_STR_EQUAL(argv[arg], "-?");
	if (help || argc > arg+1) {
	    bu_log("Usage: %s [--unsewn] [output.g]\n", argv[0]);
	    return help ? 0 : 1;
	}
	db_name = argv[arg];
    }

    ON::Begin();
    bool ok = false;
    {
	ON_Brep brep;
	if (!brep_cobb_sphere(brep, unsewn)) {
	    bu_log("ERROR: Cobb sphere construction failed\n");
	} else {
	    bu_log("Writing a Cobb unit sphere b-rep to %s...\n", db_name);
	    struct rt_wdb *outfp = wdb_fopen(db_name);
	    if (outfp) {
		unsigned char rgb[] = {50, 255, 50};
		ok = mk_id(outfp, id_name) == 0 &&
		    mk_brep(outfp, geom_name, &brep) == 0 &&
		    mk_region1(outfp, "cobb.r", geom_name, "plastic", "", rgb) == 0;
		wdb_close(outfp);
	    }
	    if (!ok)
		bu_log("ERROR: cannot write %s\n", db_name);
	}
    }
    ON::End();
    return ok ? 0 : 1;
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
