/*                 I N V A L I D _ I N M E M . C
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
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
/** @file invalid_inmem.c
 *
 * Test routines for repairing in-memory representations of invalid
 * primitives.
 *
 * We do this inmem because some of the primitive I/O routines will
 * refuse to write invalid inputs to disk, so we can't store them
 * for reuse that way.
 */

#include "common.h"
#include <string.h>
#include "vmath.h"
#include "bu/app.h"
#include "bu/vls.h"
#include "bn/tol.h"
#include "rt/geom.h"
#include "raytrace.h"

int test_rpc(void) {
    struct rt_db_internal intern;
    struct rt_rpc_internal rpc;
    struct bu_vls msg = BU_VLS_INIT_ZERO;
    struct bn_tol tol = BN_TOL_INIT_TOL;
    int issues;
    int ret = 0;

    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern.idb_minor_type = ID_RPC;
    intern.idb_ptr = &rpc;
    intern.idb_meth = &OBJ[ID_RPC];

    VSET(rpc.rpc_V, 0, 0, 0);
    VSET(rpc.rpc_H, 0, 0, 1);
    VSET(rpc.rpc_B, 1, 0, 0);
    rpc.rpc_r = 5.0;
    rpc.rpc_magic = RT_RPC_INTERNAL_MAGIC;

    VSET(rpc.rpc_B, 0.5, 0, 1.0);

    issues = OBJ[ID_RPC].ft_validate(&msg, &intern, &tol);
    if (issues == 0) {
	bu_log("RPC validate failed to catch non-perpendicular B and H!\n");
	ret = 1;
    }

    if (EDOBJ[ID_RPC].ft_repair) {
	bu_vls_trunc(&msg, 0);
	int rep = EDOBJ[ID_RPC].ft_repair(&msg, &intern, &tol, 0, NULL);
	if (rep < 0) {
	    bu_log("RPC repair returned error!\n");
	    ret = 1;
	}

	bu_vls_trunc(&msg, 0);
	issues = OBJ[ID_RPC].ft_validate(&msg, &intern, &tol);
	if (issues > 0) {
	    bu_log("RPC validation still failed after repair!\n");
	    ret = 1;
	}
    } else {
	bu_log("RPC repair missing!\n");
	ret = 1;
    }

    bu_vls_free(&msg);
    return ret;
}

int test_eto(void) {
    struct rt_db_internal intern;
    struct rt_eto_internal eto;
    struct bu_vls msg = BU_VLS_INIT_ZERO;
    struct bn_tol tol = BN_TOL_INIT_TOL;
    int issues;
    int ret = 0;

    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern.idb_minor_type = ID_ETO;
    intern.idb_ptr = &eto;
    intern.idb_meth = &OBJ[ID_ETO];

    VSET(eto.eto_V, 0, 0, 0);
    VSET(eto.eto_N, 0, 0, 1);
    /* A tilted major axis is valid when the swept ellipse clears the
     * revolution axis.  Even an explicit repair must preserve its tilt. */
    vect_t original_c = {5, 0, 1};
    VMOVE(eto.eto_C, original_c);
    eto.eto_r = 10.0;
    eto.eto_rd = 2.0;
    eto.eto_magic = RT_ETO_INTERNAL_MAGIC;
    if (!EDOBJ[ID_ETO].ft_repair) {
	bu_log("ETO repair missing!\n");
	return 1;
    }
    issues = OBJ[ID_ETO].ft_validate(&msg, &intern, &tol);
    if (issues || EDOBJ[ID_ETO].ft_repair(&msg, &intern, &tol, 0, NULL) != 1 ||
	!VEQUAL(eto.eto_C, original_c)) {
	bu_log("Valid tilted ETO was rejected or changed\n");
	ret = 1;
    }

    VSET(eto.eto_N, 0, 0, 2);
    bu_vls_trunc(&msg, 0);
    if (EDOBJ[ID_ETO].ft_repair(&msg, &intern, &tol, 0, NULL) != 0 ||
	!VEQUAL(eto.eto_C, original_c) || !EQUAL(eto.eto_N[Z], 1.0) ||
	OBJ[ID_ETO].ft_validate(&msg, &intern, &tol) != 0) {
	bu_log("ETO normal normalization failed or changed C\n");
	ret = 1;
    }

    /* At radius five, the same ellipse crosses the axis. Reject it
     * without committing even the otherwise safe normal change. */
    eto.eto_r = 5.0;
    VSET(eto.eto_N, 0, 0, 2);
    bu_vls_trunc(&msg, 0);
    if (EDOBJ[ID_ETO].ft_repair(&msg, &intern, &tol, 0, NULL) >= 0 ||
	!VEQUAL(eto.eto_C, original_c) || !EQUAL(eto.eto_N[Z], 2.0)) {
	bu_log("ETO repair changed a self-intersecting solid\n");
	ret = 1;
    }

    bu_vls_free(&msg);
    return ret;
}


int test_ehy(void) {
    struct rt_db_internal intern;
    struct rt_ehy_internal ehy;
    struct bu_vls msg = BU_VLS_INIT_ZERO;
    struct bn_tol tol = BN_TOL_INIT_TOL;
    int issues, ret = 0;

    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern.idb_minor_type = ID_EHY;
    intern.idb_ptr = &ehy;
    intern.idb_meth = &OBJ[ID_EHY];

    VSET(ehy.ehy_V, 0, 0, 0);
    VSET(ehy.ehy_H, 0, 0, 1);
    VSET(ehy.ehy_Au, 1, 0, 0);
    ehy.ehy_r1 = 5.0;
    ehy.ehy_r2 = 5.0;
    ehy.ehy_c = 1.0;
    ehy.ehy_magic = RT_EHY_INTERNAL_MAGIC;

    VSET(ehy.ehy_Au, 0.5, 0, 1.0);

    issues = OBJ[ID_EHY].ft_validate(&msg, &intern, &tol);
    if (issues == 0) {
	bu_log("EHY validate failed to catch non-perpendicular Au and H!\n");
	ret = 1;
    }

    if (EDOBJ[ID_EHY].ft_repair) {
	bu_vls_trunc(&msg, 0);
	int rep = EDOBJ[ID_EHY].ft_repair(&msg, &intern, &tol, 0, NULL);
	if (rep < 0) {
	    bu_log("EHY repair returned error!\n");
	    ret = 1;
	}

	bu_vls_trunc(&msg, 0);
	issues = OBJ[ID_EHY].ft_validate(&msg, &intern, &tol);
	if (issues > 0) {
	    bu_log("EHY validation still failed after repair!\n");
	    ret = 1;
	}
    } else {
	bu_log("EHY repair missing!\n");
	ret = 1;
    }
    bu_vls_free(&msg);
    return ret;
}

int test_epa(void) {
    struct rt_db_internal intern;
    struct rt_epa_internal epa;
    struct bu_vls msg = BU_VLS_INIT_ZERO;
    struct bn_tol tol = BN_TOL_INIT_TOL;
    int issues, ret = 0;

    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern.idb_minor_type = ID_EPA;
    intern.idb_ptr = &epa;
    intern.idb_meth = &OBJ[ID_EPA];

    VSET(epa.epa_V, 0, 0, 0);
    VSET(epa.epa_H, 0, 0, 1);
    VSET(epa.epa_Au, 1, 0, 0);
    epa.epa_r1 = 5.0;
    epa.epa_r2 = 5.0;
    epa.epa_magic = RT_EPA_INTERNAL_MAGIC;

    VSET(epa.epa_Au, 0.5, 0, 1.0);

    issues = OBJ[ID_EPA].ft_validate(&msg, &intern, &tol);
    if (issues == 0) {
	bu_log("EPA validate failed to catch non-perpendicular Au and H!\n");
	ret = 1;
    }

    if (EDOBJ[ID_EPA].ft_repair) {
	bu_vls_trunc(&msg, 0);
	int rep = EDOBJ[ID_EPA].ft_repair(&msg, &intern, &tol, 0, NULL);
	if (rep < 0) {
	    bu_log("EPA repair returned error!\n");
	    ret = 1;
	}

	bu_vls_trunc(&msg, 0);
	issues = OBJ[ID_EPA].ft_validate(&msg, &intern, &tol);
	if (issues > 0) {
	    bu_log("EPA validation still failed after repair!\n");
	    ret = 1;
	}
    } else {
	bu_log("EPA repair missing!\n");
	ret = 1;
    }
    bu_vls_free(&msg);
    return ret;
}

int test_rhc(void) {
    struct rt_db_internal intern;
    struct rt_rhc_internal rhc;
    struct bu_vls msg = BU_VLS_INIT_ZERO;
    struct bn_tol tol = BN_TOL_INIT_TOL;
    int issues, ret = 0;

    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern.idb_minor_type = ID_RHC;
    intern.idb_ptr = &rhc;
    intern.idb_meth = &OBJ[ID_RHC];

    VSET(rhc.rhc_V, 0, 0, 0);
    VSET(rhc.rhc_H, 0, 0, 1);
    VSET(rhc.rhc_B, 1, 0, 0);
    rhc.rhc_r = 5.0;
    rhc.rhc_c = 1.0;
    rhc.rhc_magic = RT_RHC_INTERNAL_MAGIC;

    VSET(rhc.rhc_B, 0.5, 0, 1.0);

    issues = OBJ[ID_RHC].ft_validate(&msg, &intern, &tol);
    if (issues == 0) {
	bu_log("RHC validate failed to catch non-perpendicular B and H!\n");
	ret = 1;
    }

    if (EDOBJ[ID_RHC].ft_repair) {
	bu_vls_trunc(&msg, 0);
	int rep = EDOBJ[ID_RHC].ft_repair(&msg, &intern, &tol, 0, NULL);
	if (rep < 0) {
	    bu_log("RHC repair returned error!\n");
	    ret = 1;
	}

	bu_vls_trunc(&msg, 0);
	issues = OBJ[ID_RHC].ft_validate(&msg, &intern, &tol);
	if (issues > 0) {
	    bu_log("RHC validation still failed after repair!\n");
	    ret = 1;
	}
    } else {
	bu_log("RHC repair missing!\n");
	ret = 1;
    }
    bu_vls_free(&msg);
    return ret;
}


/* The small right triangle has a minimum altitude more than ten
 * times the default distance tolerance.  Exercise cyclic vertex orders
 * and two unit scales with the same physical distance tolerance. */
static int
test_bot_faces(void)
{
    struct rt_db_internal ip;
    struct rt_bot_internal bot = {0};
    struct bn_tol tol = BN_TOL_INIT_TOL;
    struct bu_vls msg = BU_VLS_INIT_ZERO;
    fastf_t vertices[9] = {0};
    int indices[] = {0, 1, 2};
    const double leg = 0.01;
    const double scale = 1000.0;
    int errors = 0;

    RT_DB_INTERNAL_INIT(&ip);
    ip.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    ip.idb_type = ID_BOT;
    ip.idb_ptr = &bot;
    ip.idb_meth = &OBJ[ID_BOT];
    bot.magic = RT_BOT_INTERNAL_MAGIC;
    bot.mode = RT_BOT_SURFACE;
    bot.num_vertices = 3;
    bot.num_faces = 1;
    bot.vertices = vertices;
    bot.faces = indices;

    for (int pass = 0; pass < 2; pass++) {
	double length = pass ? leg * scale : leg;
	VSET(&vertices[3], length, 0, 0);
	VSET(&vertices[6], 0, length, 0);
	for (int first = 0; first < 3; first++) {
	    for (int j = 0; j < 3; j++)
		indices[j] = (first+j) % 3;
	    if (ip.idb_meth->ft_validate(&msg, &ip, &tol)) {
		bu_log("Valid BOT face rejected at scale %g\n", length);
		errors++;
	    }
	}
	/* All three edges are long, but the altitude is below tolerance. */
	VSET(&vertices[6], length/2, tol.dist/2, 0);
	if (!ip.idb_meth->ft_validate(&msg, &ip, &tol)) {
	    bu_log("BOT validation missed sub-tolerance altitude\n");
	    errors++;
	}
	tol.dist *= scale;
	tol.dist_sq = tol.dist * tol.dist;
    }

    VSET(&vertices[6], 0, leg * scale, 0);
    for (int pass = 0; pass < 2; pass++) {
	bot.mode = pass ? RT_BOT_SOLID : RT_BOT_SURFACE;
	for (int j = 0; j < 3; j++) {
	    int saved = indices[j];
	    for (int side = 0; side < 2; side++) {
		indices[j] = side ? (int)bot.num_vertices : -1;
		bu_vls_trunc(&msg, 0);
		if (!ip.idb_meth->ft_validate(&msg, &ip, NULL) ||
		    !strstr(bu_vls_cstr(&msg), "invalid_face")) {
		    bu_log("BOT validation missed invalid vertex index %d\n", indices[j]);
		    errors++;
		}
	    }
	    indices[j] = saved;
	}
    }
    bot.mode = RT_BOT_SURFACE;
    VSET(&vertices[6], leg, 0, 0);
    if (!ip.idb_meth->ft_validate(NULL, &ip, NULL))
	errors++;
    VSET(&vertices[6], 0, leg * scale, 0);
    if (ip.idb_meth->ft_validate(NULL, &ip, NULL))
	errors++;
    bot.vertices = NULL;
    if (!ip.idb_meth->ft_validate(NULL, &ip, NULL))
	errors++;
    bot.vertices = vertices;
    bot.faces = NULL;
    if (!ip.idb_meth->ft_validate(NULL, &ip, NULL))
	errors++;
    bu_vls_free(&msg);
    return errors;
}


int test_bot(void) {
    struct rt_db_internal intern;
    struct rt_db_internal transformed;
    struct rt_bot_internal bot = {0};

    RT_DB_INTERNAL_INIT(&intern);
    RT_DB_INTERNAL_INIT(&transformed);
    intern.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern.idb_minor_type = ID_BOT;
    intern.idb_type = ID_BOT;
    intern.idb_ptr = &bot;
    intern.idb_meth = &OBJ[ID_BOT];

    bot.magic = RT_BOT_INTERNAL_MAGIC;
    bot.bot_flags = RT_BOT_HAS_SURFACE_NORMALS;
    bot.num_faces = 1;
    bot.num_normals = 1;

    if (rt_obj_xform(&transformed, bn_mat_identity, &intern, 0, NULL) == 0) {
	bu_log("BOT transform accepted missing surface normal data!\n");
	return 1;
    }

    return 0;
}

int main(int UNUSED(argc), const char **argv) {

    bu_setprogname(argv[0]);

    int errors = 0;

    bu_log("Testing RPC...\n");
    errors += test_rpc();

    bu_log("Testing ETO...\n");
    errors += test_eto();

    bu_log("Testing EHY...\n");
    errors += test_ehy();

    bu_log("Testing EPA...\n");
    errors += test_epa();

    bu_log("Testing RHC...\n");
    errors += test_rhc();

    bu_log("Testing BOT...\n");
    errors += test_bot();
    errors += test_bot_faces();

    if (errors > 0) {
	bu_log("FAILED\n");
	return 1;
    }
    bu_log("SUCCESS\n");
    return 0;
}

/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8 cino=N-s
 */
