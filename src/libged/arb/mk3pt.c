/*                         M K 3 P T . C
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
/** @file libged/arb/mk3pt.c
 *
 * The arb mk3pt command and its deprecated 3ptarb alias.
 *
 */

#include "common.h"

#include <stdlib.h>
#include <ctype.h>
#include <string.h>

#include "bu/arg.h"
#include "rt/geom.h"
#include "ged/objects.h"

#include "../ged_private.h"


static char *p_arb3pt[] = {
    "Enter X, Y, Z for point 1: ",
    "Enter Y, Z: ",
    "Enter Z: ",
    "Enter X, Y, Z for point 2: ",
    "Enter Y, Z: ",
    "Enter Z: ",
    "Enter X, Y, Z for point 3: ",
    "Enter Y, Z: ",
    "Enter Z: "
};


int
ged_arb_mk3pt_core(struct ged *gedp, int argc, const char *argv[])
{
    int i, solve;
    vect_t vec1;
    vect_t vec2;
    fastf_t pt4[2], length, thick;
    fastf_t input_points[9];
    vect_t norm;
    fastf_t ndotv;
    char **prompts;
    struct directory *dp;
    struct rt_db_internal internal;
    struct rt_arb_internal *aip;

    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_READ_ONLY(gedp, BRLCAD_ERROR);
    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    /* initialize result */
    bu_vls_trunc(gedp->ged_result_str, 0);

    if (argc > 15) {
	ged_cmd_help_append(gedp->ged_result_str, argv[0], argv[0]);
	return BRLCAD_ERROR;
    }

    if (argc < 2) {
	bu_vls_printf(gedp->ged_result_str, "Enter name for this arb: ");
	return GED_MORE;
    }

    GED_CHECK_EXISTS(gedp, argv[1], LOOKUP_QUIET, BRLCAD_ERROR);

    /* read the three points */
    prompts = &p_arb3pt[0];
    if (argc < 11) {
	bu_vls_printf(gedp->ged_result_str, "%s", prompts[argc-2]);
	return GED_MORE;
    }

    /* preliminary calculations to check input so far */
    for (i = 0; i < 9; i++) {
	char label[32];
	snprintf(label, sizeof(label), "point coordinate %d", i + 1);
	if (_ged_parse_finite_fastf(gedp->ged_result_str, label, argv[i+2], &input_points[i]) != BRLCAD_OK)
	    return BRLCAD_ERROR;
    }
    for (i = 0; i < 3; i++) {
	vec1[i] = input_points[i] - input_points[i+3];
	vec2[i] = input_points[i] - input_points[i+6];
    }
    VCROSS(norm, vec1, vec2);
    length = MAGNITUDE(norm);
    if (ZERO(length)) {
	bu_vls_printf(gedp->ged_result_str, "%s: points are collinear\n", argv[0]);
	return BRLCAD_ERROR;
    }
    VSCALE(norm, norm, 1.0/length);

    if (argc < 12) {
	bu_vls_printf(gedp->ged_result_str, "Enter coordinate to solve for (x, y, or z): ");
	return GED_MORE;
    }

    switch (argv[11][0]) {
	case 'x':
	    if (ZERO(norm[0])) {
		bu_vls_printf(gedp->ged_result_str, "%s: X not unique in this face\n", argv[0]);
		return BRLCAD_ERROR;
	    }
	    solve = X;

	    if (argc < 13) {
		bu_vls_printf(gedp->ged_result_str, "Enter the Y, Z coordinate values: ");
		return GED_MORE;
	    }
	    if (argc < 14) {
		bu_vls_printf(gedp->ged_result_str, "Enter the Z coordinate value: ");
		return GED_MORE;
	    }

	    if (_ged_parse_finite_fastf(gedp->ged_result_str, "fourth point Y", argv[12], &pt4[0]) != BRLCAD_OK ||
		_ged_parse_finite_fastf(gedp->ged_result_str, "fourth point Z", argv[13], &pt4[1]) != BRLCAD_OK)
		return BRLCAD_ERROR;
	    pt4[0] *= gedp->dbip->dbi_local2base;
	    pt4[1] *= gedp->dbip->dbi_local2base;
	    break;

	case 'y':
	    if (ZERO(norm[1])) {
		bu_vls_printf(gedp->ged_result_str, "%s: Y not unique in this face\n", argv[0]);
		return BRLCAD_ERROR;
	    }
	    solve = Y;

	    if (argc < 13) {
		bu_vls_printf(gedp->ged_result_str, "Enter the X, Z coordinate values: ");
		return GED_MORE;
	    }
	    if (argc < 14) {
		bu_vls_printf(gedp->ged_result_str, "Enter the Z coordinate value: ");
		return GED_MORE;
	    }

	    if (_ged_parse_finite_fastf(gedp->ged_result_str, "fourth point X", argv[12], &pt4[0]) != BRLCAD_OK ||
		_ged_parse_finite_fastf(gedp->ged_result_str, "fourth point Z", argv[13], &pt4[1]) != BRLCAD_OK)
		return BRLCAD_ERROR;
	    pt4[0] *= gedp->dbip->dbi_local2base;
	    pt4[1] *= gedp->dbip->dbi_local2base;
	    break;

	case 'z':
	    if (ZERO(norm[2])) {
		bu_vls_printf(gedp->ged_result_str, "%s: Z not unique in this face\n", argv[0]);
		return BRLCAD_ERROR;
	    }
	    solve = Z;

	    if (argc < 13) {
		bu_vls_printf(gedp->ged_result_str, "Enter the X, Y coordinate values: ");
		return GED_MORE;
	    }
	    if (argc < 14) {
		bu_vls_printf(gedp->ged_result_str, "Enter the Y coordinate value: ");
		return GED_MORE;
	    }

	    if (_ged_parse_finite_fastf(gedp->ged_result_str, "fourth point X", argv[12], &pt4[0]) != BRLCAD_OK ||
		_ged_parse_finite_fastf(gedp->ged_result_str, "fourth point Y", argv[13], &pt4[1]) != BRLCAD_OK)
		return BRLCAD_ERROR;
	    pt4[0] *= gedp->dbip->dbi_local2base;
	    pt4[1] *= gedp->dbip->dbi_local2base;
	    break;

	default:
	    bu_vls_printf(gedp->ged_result_str, "%s: coordinate must be x, y, or z\n", argv[0]);
	    return BRLCAD_ERROR;
    }

    if (argc < 15) {
	bu_vls_printf(gedp->ged_result_str, "Enter thickness for this arb: ");
	return GED_MORE;
    }

    if (_ged_parse_finite_fastf(gedp->ged_result_str, "thickness", argv[14], &thick) != BRLCAD_OK)
	return BRLCAD_ERROR;
    if (ZERO(thick)) {
	bu_vls_printf(gedp->ged_result_str, "%s: thickness = 0.0\n", argv[0]);
	return BRLCAD_ERROR;
    }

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

    for (i = 0; i < 3; i++) {
	/* the three given vertices */
	VSET(aip->pt[i], input_points[i*3]*gedp->dbip->dbi_local2base,
	     input_points[i*3+1]*gedp->dbip->dbi_local2base,
	     input_points[i*3+2]*gedp->dbip->dbi_local2base);
    }

    thick *= gedp->dbip->dbi_local2base;

    ndotv = VDOT(aip->pt[0], norm);

    switch (solve) {

	case X:
	    /* solve for x-coord of 4th point */
	    aip->pt[3][Y] = pt4[0]; /* y-coord */
	    aip->pt[3][Z] = pt4[1]; /* z-coord */
	    aip->pt[3][X] =  (ndotv
			      - norm[Y] * aip->pt[3][Y]
			      - norm[Z] * aip->pt[3][Z])
		/ norm[X];	/* x-coord */
	    break;

	case Y:
	    /* solve for y-coord of 4th point */
	    aip->pt[3][X] = pt4[0]; /* x-coord */
	    aip->pt[3][Z] = pt4[1]; /* z-coord */
	    aip->pt[3][Y] =  (ndotv
			      - norm[X] * aip->pt[3][X]
			      - norm[Z] * aip->pt[3][Z])
		/ norm[Y];	/* y-coord */
	    break;

	case Z:
	    /* solve for z-coord of 4th point */
	    aip->pt[3][X] = pt4[0]; /* x-coord */
	    aip->pt[3][Y] = pt4[1]; /* y-coord */
	    aip->pt[3][Z] =  (ndotv
			      - norm[X] * aip->pt[3][X]
			      - norm[Y] * aip->pt[3][Y])
		/ norm[Z];	/* z-coord */
	    break;

	default:
	    bu_free((void *)internal.idb_ptr, "rt_arb_internal");
	    bu_vls_printf(gedp->ged_result_str, "%s: bad coordinate to solve for\n", argv[0]);
	    return BRLCAD_ERROR;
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

    GED_DB_DIRADD(gedp, dp, argv[1], RT_DIR_PHONY_ADDR, 0, RT_DIR_SOLID, (void *)&internal.idb_type, BRLCAD_ERROR);

    GED_DB_PUT_INTERN(gedp, dp, &internal, BRLCAD_ERROR);

    return BRLCAD_OK;
}


int
ged_3ptarb_core(struct ged *gedp, int argc, const char *argv[])
{
    bu_log("WARNING: '3ptarb' is deprecated and will be removed in a future release; use 'arb mk3pt' instead.\n");
    return ged_arb_mk3pt_core(gedp, argc, argv);
}

static const char * const threeptarb_coord_keywords[] = {"x", "y", "z", NULL};
static const struct bu_arg_operand threeptarb_schema_operands[] = {
    BU_ARG_OPERAND("name", BU_ARG_VALUE_STRING, 1, 1,
	"New ARB name", NULL),
    BU_ARG_OPERAND("face_points", BU_ARG_VALUE_NUMBER, 9, 9,
	"Three X Y Z face points", NULL),
    BU_ARG_OPERAND_KEYWORDS("solved_coordinate", BU_ARG_VALUE_KEYWORD, 1, 1,
	"Coordinate to solve", NULL, threeptarb_coord_keywords),
    BU_ARG_OPERAND("fourth_point_coordinates", BU_ARG_VALUE_NUMBER, 2, 2,
	"Known coordinates of the fourth point", NULL),
    BU_ARG_OPERAND("thickness", BU_ARG_VALUE_NUMBER, 1, 1,
	"ARB thickness", NULL),
    BU_ARG_OPERAND_NULL
};
const struct bu_arg_schema ged_arb_mk3pt_schema = {
    "mk3pt", "Create an ARB from three points", NULL,
    threeptarb_schema_operands, BU_ARG_PARSE_STOP_AT_FIRST_OPERAND,
    BU_ARG_SCHEMA_CONSTRAINTS(NULL, NULL)
};
const struct bu_arg_schema ged_3ptarb_schema = {
    "3ptarb", "Create an ARB from three points", NULL,
    threeptarb_schema_operands, BU_ARG_PARSE_STOP_AT_FIRST_OPERAND,
    BU_ARG_SCHEMA_CONSTRAINTS(NULL, NULL)
};

/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
