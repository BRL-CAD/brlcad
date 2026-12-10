/*                         M K R O T F . C
 * BRL-CAD
 *
 * Copyright (c) 2008-2026 United States Government as represented by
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
/** @file libged/arb/mkrotf.c
 *
 * The arb mkrotf command and its deprecated rfarb alias.
 *
 */

#include "common.h"

#include <stdlib.h>
#include <ctype.h>
#include <string.h>

#include "rt/geom.h"
#include "../ged_private.h"


int
ged_arb_mkrotf_core(struct ged *gedp, int argc, const char *argv[])
{
    struct directory *dp;
    struct rt_db_internal internal;
    struct rt_arb_internal *aip;

    int i;
    int solve[3];
    vect_t norm;
    fastf_t ndotv;

    fastf_t known_pt[3];
    fastf_t pt[3][2];
    fastf_t thick;
    fastf_t rota;
    fastf_t fba;

    static const char *usage = "name pX pY pZ rA fbA c X Y c X Y c X Y th";

    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_READ_ONLY(gedp, BRLCAD_ERROR);
    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    /* initialize result */
    bu_vls_trunc(gedp->ged_result_str, 0);

    if (argc > 17) {
	bu_vls_printf(gedp->ged_result_str, "Usage: %s %s", argv[0], usage);
	return BRLCAD_ERROR;
    }

    if (argc < 2) {
	bu_vls_printf(gedp->ged_result_str, "Enter name for this arb: ");
	return GED_MORE;
    }

    if (db_lookup(gedp->dbip, argv[1], LOOKUP_QUIET) != RT_DIR_NULL) {
	bu_vls_printf(gedp->ged_result_str, "%s: %s already exists\n", argv[0], argv[1]);
	return BRLCAD_ERROR;
    }

    if (argc < 5) {
	static const char *point_prompts[] = {
	    "Enter X, Y, Z of the known point: ",
	    "Enter Y, Z: ",
	    "Enter Z: "
	};
	bu_vls_printf(gedp->ged_result_str, "%s", point_prompts[argc-2]);
	return GED_MORE;
    }

    if (_ged_parse_finite_fastf(gedp->ged_result_str, "known point X", argv[2], &known_pt[X]) != BRLCAD_OK ||
	_ged_parse_finite_fastf(gedp->ged_result_str, "known point Y", argv[3], &known_pt[Y]) != BRLCAD_OK ||
	_ged_parse_finite_fastf(gedp->ged_result_str, "known point Z", argv[4], &known_pt[Z]) != BRLCAD_OK) {
	bu_vls_printf(gedp->ged_result_str, "%s: bad value - %s %s %s",
		      argv[0], argv[2], argv[3], argv[4]);
	return BRLCAD_ERROR;
    }

    if (argc < 6) {
	bu_vls_printf(gedp->ged_result_str, "Enter ROTATION angle (deg): ");
	return GED_MORE;
    }
    if (_ged_parse_finite_fastf(gedp->ged_result_str, "rotation angle", argv[5], &rota) != BRLCAD_OK) {
	bu_vls_printf(gedp->ged_result_str, "%s: bad rotation angle - %s", argv[0], argv[5]);
	return BRLCAD_ERROR;
    }

    if (argc < 7) {
	bu_vls_printf(gedp->ged_result_str, "Enter FALL BACK angle (deg): ");
	return GED_MORE;
    }
    if (_ged_parse_finite_fastf(gedp->ged_result_str, "fallback angle", argv[6], &fba) != BRLCAD_OK) {
	bu_vls_printf(gedp->ged_result_str, "%s: bad fallback angle - %s", argv[0], argv[6]);
	return BRLCAD_ERROR;
    }

    rota *= DEG2RAD;
    fba *= DEG2RAD;

    /* calculate plane defined by these angles */
    norm[0] = cos(fba) * cos(rota);
    norm[1] = cos(fba) * sin(rota);
    norm[2] = sin(fba);

    for (i = 0; i < 3; i++) {
	const char *coordinate_prompt = NULL;
	const char *last_coordinate_prompt = NULL;
	if (argc < 8+3*i) {
	    bu_vls_printf(gedp->ged_result_str,
			  "POINT %d...\nEnter coordinate to solve for (x, y, or z): ", i+2);
	    return GED_MORE;
	}
	switch (argv[7+3*i][0]) {
	    case 'x':
		if (ZERO(norm[0])) {
		    bu_vls_printf(gedp->ged_result_str, "X not unique in this face\n");
		    return BRLCAD_ERROR;
		}
		solve[i] = X;
		coordinate_prompt = "Enter the Y, Z coordinate values: ";
		last_coordinate_prompt = "Enter the Z coordinate value: ";
		break;

	    case 'y':
		if (ZERO(norm[1])) {
		    bu_vls_printf(gedp->ged_result_str, "Y not unique in this face\n");
		    return BRLCAD_ERROR;
		}
		solve[i] = Y;
		coordinate_prompt = "Enter the X, Z coordinate values: ";
		last_coordinate_prompt = "Enter the Z coordinate value: ";
		break;

	    case 'z':
		if (ZERO(norm[2])) {
		    bu_vls_printf(gedp->ged_result_str, "Z not unique in this face\n");
		    return BRLCAD_ERROR;
		}
		solve[i] = Z;
		coordinate_prompt = "Enter the X, Y coordinate values: ";
		last_coordinate_prompt = "Enter the Y coordinate value: ";
		break;

	    default:
		bu_vls_printf(gedp->ged_result_str, "coordinate must be x, y, or z\n");
		return BRLCAD_ERROR;
	}

	if (argc < 9+3*i) {
	    bu_vls_printf(gedp->ged_result_str, "%s", coordinate_prompt);
	    return GED_MORE;
	}
	if (argc < 10+3*i) {
	    bu_vls_printf(gedp->ged_result_str, "%s", last_coordinate_prompt);
	    return GED_MORE;
	}
	if (_ged_parse_finite_fastf(gedp->ged_result_str, "face coordinate", argv[7+3*i+1], &pt[i][X]) != BRLCAD_OK ||
	    _ged_parse_finite_fastf(gedp->ged_result_str, "face coordinate", argv[7+3*i+2], &pt[i][Y]) != BRLCAD_OK) {
	    bu_vls_printf(gedp->ged_result_str, "%s: at least one bad value - %s %s",
			  argv[0], argv[7+3*i+1], argv[7+3*i+2]);
	    return BRLCAD_ERROR;
	}
	pt[i][X] *= gedp->dbip->dbi_local2base;
	pt[i][Y] *= gedp->dbip->dbi_local2base;
    }

    if (argc < 17) {
	bu_vls_printf(gedp->ged_result_str, "Enter thickness for this arb: ");
	return GED_MORE;
    }
    if (_ged_parse_finite_fastf(gedp->ged_result_str, "thickness", argv[7+3*3], &thick) != BRLCAD_OK || ZERO(thick)) {
	bu_vls_printf(gedp->ged_result_str, "%s: bad thickness - %s", argv[0], argv[7+3*3]);
	return BRLCAD_ERROR;
    }
    thick *= gedp->dbip->dbi_local2base;

    RT_DB_INTERNAL_INIT(&internal);
    internal.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    internal.idb_type = ID_ARB8;
    internal.idb_meth = &OBJ[ID_ARB8];
    BU_ALLOC(internal.idb_ptr, struct rt_arb_internal);
    aip = (struct rt_arb_internal *)internal.idb_ptr;
    aip->magic = RT_ARB_INTERNAL_MAGIC;

    for (i = 0; i < 8; i++) {
	VSET(aip->pt[i], 0.0, 0.0, 0.0);
    }

    VSCALE(aip->pt[0], known_pt, gedp->dbip->dbi_local2base);

    ndotv = VDOT(aip->pt[0], norm);

    /* calculate the unknown coordinate for points 2, 3, 4 */
    for (i = 0; i < 3; i++) {
	int j;
	j = i+1;

	switch (solve[i]) {
	    case X:
		aip->pt[j][Y] = pt[i][0];
		aip->pt[j][Z] = pt[i][1];
		aip->pt[j][X] = (ndotv
				 - norm[1] * aip->pt[j][Y]
				 - norm[2] * aip->pt[j][Z])
		    / norm[0];
		break;
	    case Y:
		aip->pt[j][X] = pt[i][0];
		aip->pt[j][Z] = pt[i][1];
		aip->pt[j][Y] = (ndotv
				 - norm[0] * aip->pt[j][X]
				 - norm[2] * aip->pt[j][Z])
		    / norm[1];
		break;
	    case Z:
		aip->pt[j][X] = pt[i][0];
		aip->pt[j][Y] = pt[i][1];
		aip->pt[j][Z] = (ndotv
				 - norm[0] * aip->pt[j][X]
				 - norm[1] * aip->pt[j][Y])
		    / norm[2];
		break;

	    default:
		return BRLCAD_ERROR;
	}
    }

    /* calculate the remaining 4 vertices */
    for (i = 0; i < 4; i++) {
	VJOIN1(aip->pt[i+4], aip->pt[i], thick, norm);
    }

    {
	struct rt_arb_internal suggestion;
	int suggestion_type = 0;
	if (_ged_validate_arb(gedp, &internal, "object was not created", ARB8,
			      &suggestion, &suggestion_type) != BRLCAD_OK) {
	    if (suggestion_type)
		_ged_append_arb_put_suggestion(gedp, "put", argv[1], &suggestion);
	    rt_db_free_internal(&internal);
	    return BRLCAD_ERROR;
	}
    }

    dp = db_diradd(gedp->dbip, argv[1], RT_DIR_PHONY_ADDR, 0, RT_DIR_SOLID, (void *)&internal.idb_type);
    if (dp == RT_DIR_NULL) {
	bu_vls_printf(gedp->ged_result_str, "%s: Cannot add %s to the directory\n", argv[0], argv[1]);
	return BRLCAD_ERROR;
    }

    if (rt_db_put_internal(dp, gedp->dbip, &internal) < 0) {
	rt_db_free_internal(&internal);
	bu_vls_printf(gedp->ged_result_str, "%s: Database write error, aborting.\n", argv[0]);
	return BRLCAD_ERROR;
    }

    return BRLCAD_OK;
}


int
ged_rfarb_core(struct ged *gedp, int argc, const char *argv[])
{
    bu_log("WARNING: 'rfarb' is deprecated and will be removed in a future release; use 'arb mkrotf' instead.\n");
    return ged_arb_mkrotf_core(gedp, argc, argv);
}

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
