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

#include "bu/arg.h"
#include "rt/geom.h"
#include "../ged_private.h"

static int
rfarb_thickness_validate(struct bu_vls *msg, const char *arg)
{
    char *end = NULL;
    double value;

    if (!arg || !arg[0])
	goto invalid;
    value = strtod(arg, &end);
    if (!end || *end || ZERO(value))
	goto invalid;
    return 0;

invalid:
    if (msg)
	bu_vls_printf(msg, "thickness must be nonzero");
    return -1;
}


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

    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_READ_ONLY(gedp, BRLCAD_ERROR);
    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    /* initialize result */
    bu_vls_trunc(gedp->ged_result_str, 0);

    if (argc > 17) {
	ged_cmd_help_append(gedp->ged_result_str, argv[0], argv[0]);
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

static const char * const rfarb_coord_keywords[] = {"x", "y", "z", NULL};
static const struct bu_arg_operand rfarb_schema_operands[] = {
    BU_ARG_OPERAND("name", BU_ARG_VALUE_STRING, 1, 1, "New ARB name", NULL),
    BU_ARG_OPERAND("known_point", BU_ARG_VALUE_NUMBER, 3, 3, "Known X Y Z point", NULL),
    BU_ARG_OPERAND("angles", BU_ARG_VALUE_NUMBER, 2, 2, "Rotation and fallback angles", NULL),
    BU_ARG_OPERAND_KEYWORDS("coordinate_1", BU_ARG_VALUE_KEYWORD, 1, 1,
	"First coordinate to solve", NULL, rfarb_coord_keywords),
    BU_ARG_OPERAND("point_1", BU_ARG_VALUE_NUMBER, 2, 2, "First pair of known coordinates", NULL),
    BU_ARG_OPERAND_KEYWORDS("coordinate_2", BU_ARG_VALUE_KEYWORD, 1, 1,
	"Second coordinate to solve", NULL, rfarb_coord_keywords),
    BU_ARG_OPERAND("point_2", BU_ARG_VALUE_NUMBER, 2, 2, "Second pair of known coordinates", NULL),
    BU_ARG_OPERAND_KEYWORDS("coordinate_3", BU_ARG_VALUE_KEYWORD, 1, 1,
	"Third coordinate to solve", NULL, rfarb_coord_keywords),
    BU_ARG_OPERAND("point_3", BU_ARG_VALUE_NUMBER, 2, 2, "Third pair of known coordinates", NULL),
    BU_ARG_OPERAND_VALIDATE("thickness", BU_ARG_VALUE_NUMBER, 1, 1,
	rfarb_thickness_validate, "Nonzero ARB thickness", NULL),
    BU_ARG_OPERAND_NULL
};
const struct bu_arg_schema ged_arb_mkrotf_schema = BU_ARG_SCHEMA(
    "mkrotf", "Create an ARB from a point and plane angles", NULL,
    rfarb_schema_operands, BU_ARG_PARSE_STOP_AT_FIRST_OPERAND,
    BU_ARG_SCHEMA_META(NULL, NULL, NULL, NULL));
const struct bu_arg_schema ged_rfarb_schema = BU_ARG_SCHEMA(
    "rfarb", "Create an ARB from a point and plane angles", NULL,
    rfarb_schema_operands, BU_ARG_PARSE_STOP_AT_FIRST_OPERAND,
    BU_ARG_SCHEMA_META(NULL, NULL, NULL, NULL));

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
