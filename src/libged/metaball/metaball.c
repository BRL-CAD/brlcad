/*                         E D I T _ M E T A B A L L . C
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
/** @file libged/edit_metaball.c
 *
 * Functions -
 *
 *
 */

#include "common.h"

#include <string.h>

#include "bu/cmd.h"
#include "bu/arg.h"
#include "rt/geom.h"
#include "raytrace.h"
#include "wdb.h"

#include "../ged_private.h"


struct metaball_move_args {
    int relative;
};


static int
metaball_point_schema_validate(const struct bu_arg_schema *schema,
	size_t argc, const char **argv, size_t cursor_arg,
	struct bu_arg_validate_result *result)
{
    size_t i = 0;
    size_t head_count;
    size_t point_count;
    fastf_t point[3] = VINIT_ZERO;
    int partial;
    int ret;

    ret = bu_arg_schema_validate_syntax(schema, argc, argv, cursor_arg, result);
    if (ret || result->state == BU_ARG_VALIDATE_INVALID || cursor_arg < argc)
	return ret;

    /* Both command families accept a point as one packed token or as three
     * separate coordinates.  Locate the options-first positional suffix and
     * validate that semantic group as a unit. */
    while (i < argc) {
	int span;
	if (BU_STR_EQUAL(argv[i], "--")) {
	    i++;
	    break;
	}
	span = bu_arg_schema_option_span(schema, argc - i, argv + i);
	if (span <= 0)
	    break;
	i += (size_t)span;
    }
    head_count = strstr(schema->name, "add_metaball_pnt") ? 1 : 2;
    point_count = argc >= i + head_count ? argc - i - head_count : 0;
    if ((point_count == 1 || point_count == 3) &&
	bu_arg_vector3_from_argv(point, point_count,
	    (const char * const *)(argv + i + head_count)) == (int)point_count) {
	result->semantic_provider = "ged.vector_group";
	return 0;
	}

    partial = point_count < 3;
    for (size_t pi = 0; partial && pi < point_count; pi++)
	partial = bu_arg_number_from_str(NULL, &point[pi], argv[i + head_count + pi]);
    bu_arg_validate_result_clear(result);
    result->state = partial ? BU_ARG_VALIDATE_INCOMPLETE : BU_ARG_VALIDATE_INVALID;
    result->token_start = argc;
    result->token_end = argc;
    result->expected = partial ? BU_ARG_EXPECT_OPERAND : BU_ARG_EXPECT_NONE;
    result->completion_type = BU_ARG_VALUE_VECTOR;
    result->hint = partial ?
	"packed point or three coordinates required" : "invalid XYZ point";
    return 0;
}


static const struct bu_arg_operand metaball_delete_operands[] = {
    BU_ARG_OPERAND("metaball", BU_ARG_VALUE_DB_PATH, 1, 1,
	"Metaball object or path", "ged.db_path"),
    BU_ARG_OPERAND("point_index", BU_ARG_VALUE_INTEGER, 1, 1,
	"Metaball point index", NULL),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_shape metaball_vector3_shape =
    BU_ARG_SHAPE(BU_ARG_SHAPE_VECTOR3, 1, 3,
	"packed or three-component XYZ point", NULL, NULL);
static const struct bu_arg_operand metaball_move_operands[] = {
    BU_ARG_OPERAND("metaball", BU_ARG_VALUE_DB_PATH, 1, 1,
	"Metaball object or path", "ged.db_path"),
    BU_ARG_OPERAND("point_index", BU_ARG_VALUE_INTEGER, 1, 1,
	"Metaball point index", NULL),
    BU_ARG_OPERAND_SHAPED("point", BU_ARG_VALUE_VECTOR, 1, 3, NULL,
	"Packed point or three XYZ coordinates", "ged.vector_group",
	&metaball_vector3_shape),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_operand metaball_add_operands[] = {
    BU_ARG_OPERAND("metaball", BU_ARG_VALUE_DB_PATH, 1, 1,
	"Metaball object or path", "ged.db_path"),
    BU_ARG_OPERAND_SHAPED("point", BU_ARG_VALUE_VECTOR, 1, 3, NULL,
	"Packed point or three XYZ coordinates", "ged.vector_group",
	&metaball_vector3_shape),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_option metaball_move_options[] = {
    BU_ARG_FLAG("r", NULL, struct metaball_move_args, relative,
	"Interpret point relative to current point"),
    BU_ARG_OPTION_NULL
};
#define METABALL_SCHEMA(_id, _name, _help, _options, _operands, _validator) \
    static const struct bu_arg_schema _id = { \
	_name, _help, _options, _operands, BU_ARG_PARSE_OPTIONS_FIRST, \
	BU_ARG_SCHEMA_CONSTRAINTS(_validator, NULL) \
    }
METABALL_SCHEMA(metaball_delete_schema, "metaball_delete_pnt", "Delete a metaball point",
    NULL, metaball_delete_operands, NULL);
METABALL_SCHEMA(metaball_move_schema, "metaball_move_pnt", "Move a metaball point",
    metaball_move_options, metaball_move_operands, metaball_point_schema_validate);
METABALL_SCHEMA(mouse_move_metaball_schema, "mouse_move_metaball_pnt", "Move a metaball point from mouse input",
    metaball_move_options, metaball_move_operands, metaball_point_schema_validate);
METABALL_SCHEMA(mouse_add_metaball_schema, "mouse_add_metaball_pnt", "Add a metaball point from mouse input",
    NULL, metaball_add_operands, metaball_point_schema_validate);
#undef METABALL_SCHEMA

/*
 * Returns the index for the metaball point matching mbpp.
 */
int
_ged_get_metaball_i_pnt(struct rt_metaball_internal *mbip, struct wdb_metaball_pnt *mbpp)
{
    struct wdb_metaball_pnt *curr_mbpp;
    int mbp_i = 0;

    for (BU_LIST_FOR(curr_mbpp, wdb_metaball_pnt, &mbip->metaball_ctrl_head)) {
	if (curr_mbpp == mbpp)
	    return mbp_i;

	++mbp_i;
    }

    return -1;
}


struct wdb_metaball_pnt *
find_metaball_pnt_nearest_pnt(const struct bu_list *metaball_hd, const point_t model_pt, matp_t view2model)
{
    struct wdb_metaball_pnt *mbpp;
    struct wdb_metaball_pnt *nearest=(struct wdb_metaball_pnt *)NULL;
    struct bn_tol tmp_tol;
    fastf_t min_dist = MAX_FASTF;
    vect_t dir, work;

    tmp_tol.magic = BN_TOL_MAGIC;
    tmp_tol.dist = 0.0;
    tmp_tol.dist_sq = tmp_tol.dist * tmp_tol.dist;
    tmp_tol.perp = 0.0;
    tmp_tol.para = 1.0 - tmp_tol.perp;

    /* get a direction vector in model space corresponding to z-direction in view */
    VSET(work, 0.0, 0.0, 1.0);
    MAT4X3VEC(dir, view2model, work);

    for (BU_LIST_FOR(mbpp, wdb_metaball_pnt, metaball_hd)) {
	fastf_t dist;

	dist = bg_dist_line3_pnt3(model_pt, dir, mbpp->coord);
	if (dist < min_dist) {
	    min_dist = dist;
	    nearest = mbpp;
	}
    }

    return nearest;
}


int
ged_find_metaball_pnt_nearest_pnt(struct ged *gedp, int argc, const char *argv[])
{
    static const char *usage = "metaball x y z";
    struct directory *dp;
    struct rt_db_internal intern;
    struct wdb_metaball_pnt *nearest;
    point_t model_pt;
    double scan[3];
    mat_t mat;
    int pt_i;
    const char *last;

    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_VIEW(gedp, BRLCAD_ERROR);
    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    /* initialize result */
    bu_vls_trunc(gedp->ged_result_str, 0);

    /* must be wanting help */
    if (argc == 1) {
	bu_vls_printf(gedp->ged_result_str, "Usage: %s %s", argv[0], usage);
	return GED_HELP;
    }

    if (argc != 3 && argc != 5) {
	bu_vls_printf(gedp->ged_result_str, "Usage: %s %s", argv[0], usage);
	return BRLCAD_ERROR;
    }

    if ((last = strrchr(argv[1], '/')) == NULL)
	last = argv[1];
    else
	++last;

    if (last[0] == '\0') {
	bu_vls_printf(gedp->ged_result_str, "%s: illegal input - %s", argv[0], argv[1]);
	return BRLCAD_ERROR;
    }

    dp = db_lookup(gedp->dbip, last, LOOKUP_QUIET);
    if (dp == RT_DIR_NULL) {
	bu_vls_printf(gedp->ged_result_str, "%s: failed to find %s", argv[0], argv[1]);
	return BRLCAD_ERROR;
    }

    if (argc == 3) {
	if (sscanf(argv[2], "%lf %lf %lf", &scan[X], &scan[Y], &scan[Z]) != 3) {
	    bu_vls_printf(gedp->ged_result_str, "%s: bad point - %s", argv[0], argv[2]);
	    return BRLCAD_ERROR;
	}
    } else if (sscanf(argv[2], "%lf", &scan[X]) != 1 ||
	       sscanf(argv[3], "%lf", &scan[Y]) != 1 ||
	       sscanf(argv[4], "%lf", &scan[Z]) != 1) {
	bu_vls_printf(gedp->ged_result_str, "%s: bad X, Y or Z", argv[0]);
	return BRLCAD_ERROR;
    }
    /* convert from double to fastf_t */
    VMOVE(model_pt, scan);

    struct rt_wdb *wdbp = wdb_dbopen(gedp->dbip, RT_WDB_TYPE_DB_DEFAULT);
    if (wdb_import_from_path2(gedp->ged_result_str, &intern, argv[1], wdbp, mat) & BRLCAD_ERROR) {
	return BRLCAD_ERROR;
    }

    nearest = find_metaball_pnt_nearest_pnt(&((struct rt_metaball_internal *)intern.idb_ptr)->metaball_ctrl_head,
					    model_pt, gedp->ged_gvp->gv_view2model);
    pt_i = _ged_get_metaball_i_pnt((struct rt_metaball_internal *)intern.idb_ptr, nearest);
    rt_db_free_internal(&intern);

    if (pt_i < 0) {
	bu_vls_printf(gedp->ged_result_str, "%s: failed to find point for %s", argv[0], argv[1]);
	return BRLCAD_ERROR;
    }

    bu_vls_printf(gedp->ged_result_str, "%d", pt_i);
    return BRLCAD_OK;
}


struct wdb_metaball_pnt *
_ged_metaball_add_pnt(struct rt_metaball_internal *mbip, struct wdb_metaball_pnt *mbp, const point_t new_pt)
{
    struct wdb_metaball_pnt *newmbp = NULL;
    RT_METABALL_CK_MAGIC(mbip);

    if (mbp) {
	BU_CKMAG(mbp, WDB_METABALLPT_MAGIC, "metaball point");
    } else {
	/* add new point to end of metaball solid */
	struct wdb_metaball_pnt *last = BU_LIST_LAST(wdb_metaball_pnt, &mbip->metaball_ctrl_head);

	if (last->l.magic == BU_LIST_HEAD_MAGIC) {
	    BU_GET(newmbp, struct wdb_metaball_pnt);
	    newmbp->l.magic = WDB_METABALLPT_MAGIC;
	    newmbp->field_strength = 1.0;
	    newmbp->blobbiness = 1.0;
	    VMOVE(newmbp->coord, new_pt);
	    BU_LIST_INSERT(&mbip->metaball_ctrl_head, &newmbp->l);
	    return newmbp;
	}
    }

    /* build new point */
    BU_GET(newmbp, struct wdb_metaball_pnt);
    newmbp->l.magic = WDB_METABALLPT_MAGIC;
    newmbp->field_strength = 1.0;
    newmbp->blobbiness = 1.0;
    VMOVE(newmbp->coord, new_pt);

    if (mbp) {
	/* append after current point */
	BU_LIST_APPEND(&mbp->l, &newmbp->l);
    } else {
	/* add to end of metaball solid */
	BU_LIST_INSERT(&mbip->metaball_ctrl_head, &newmbp->l);
    }

    return newmbp;
}


int
ged_metaball_add_pnt_core(struct ged *gedp, int argc, const char *argv[])
{
    struct directory *dp;
    struct rt_db_internal intern;
    struct rt_metaball_internal *mbip;
    mat_t mat;
    point_t view_mb_pt;
    point_t view_coord;
    point_t mb_pt;
    struct wdb_metaball_pnt *lastmbp;
    double scan[3];
    const char *last;

    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_VIEW(gedp, BRLCAD_ERROR);
    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    /* initialize result */
    bu_vls_trunc(gedp->ged_result_str, 0);

    /* must be wanting help */
    if (argc == 1) {
	ged_cmd_help_append(gedp->ged_result_str, argv[0], argv[0]);
	return GED_HELP;
    }

    if (bu_arg_schema_parse_complete(&mouse_add_metaball_schema, NULL,
	gedp->ged_result_str, argc - 1, argv + 1) < 0) {
	ged_cmd_help_append(gedp->ged_result_str, argv[0], argv[0]);
	return BRLCAD_ERROR;
    }
    if (argc != 3) {
	ged_cmd_help_append(gedp->ged_result_str, argv[0], argv[0]);
	return BRLCAD_ERROR;
    }

    if ((last = strrchr(argv[1], '/')) == NULL)
	last = argv[1];
    else
	++last;

    if (last[0] == '\0') {
	bu_vls_printf(gedp->ged_result_str, "%s: illegal input - %s", argv[0], argv[1]);
	return BRLCAD_ERROR;
    }

    dp = db_lookup(gedp->dbip, last, LOOKUP_QUIET);
    if (dp == RT_DIR_NULL) {
	bu_vls_printf(gedp->ged_result_str, "%s: failed to find %s", argv[0], argv[1]);
	return BRLCAD_ERROR;
    }

	{
	fastf_t parsed[3] = {0.0, 0.0, 0.0};
	const char *point_argv[1] = {argv[2]};
	if (bu_arg_vector3_from_argv(parsed, 1, point_argv) != 1) {
	bu_vls_printf(gedp->ged_result_str, "%s: bad point - %s", argv[0], argv[2]);
	return BRLCAD_ERROR;
	}
	for (size_t i = 0; i < 3; i++)
	    scan[i] = parsed[i];
    }
    /* convert from double to fastf_t */
    VMOVE(view_mb_pt, scan);

    struct rt_wdb *wdbp = wdb_dbopen(gedp->dbip, RT_WDB_TYPE_DB_DEFAULT);
    if (wdb_import_from_path2(gedp->ged_result_str, &intern, argv[1], wdbp, mat) == BRLCAD_ERROR) {
	return BRLCAD_ERROR;
    }

    if (intern.idb_major_type != DB5_MAJORTYPE_BRLCAD ||
	intern.idb_minor_type != DB5_MINORTYPE_BRLCAD_METABALL) {
	bu_vls_printf(gedp->ged_result_str, "Object not a METABALL");
	rt_db_free_internal(&intern);

	return BRLCAD_ERROR;
    }

    mbip = (struct rt_metaball_internal *)intern.idb_ptr;

    /* use the view z from the last metaball point */
    lastmbp = BU_LIST_LAST(wdb_metaball_pnt, &mbip->metaball_ctrl_head);

    MAT4X3PNT(view_coord, gedp->ged_gvp->gv_model2view, lastmbp->coord);
    view_mb_pt[Z] = view_coord[Z];
    MAT4X3PNT(mb_pt, gedp->ged_gvp->gv_view2model, view_mb_pt);

    if (_ged_metaball_add_pnt(mbip, (struct wdb_metaball_pnt *)NULL, mb_pt) == (struct wdb_metaball_pnt *)NULL) {
	rt_db_free_internal(&intern);
	bu_vls_printf(gedp->ged_result_str, "%s: cannot move point there", argv[0]);
	return BRLCAD_ERROR;
    }

    {
	mat_t invmat;
	struct wdb_metaball_pnt *curr_mbp;
	point_t curr_pt;

	bn_mat_inv(invmat, mat);
	for (BU_LIST_FOR(curr_mbp, wdb_metaball_pnt, &mbip->metaball_ctrl_head)) {
	    MAT4X3PNT(curr_pt, invmat, curr_mbp->coord);
	    VMOVE(curr_mbp->coord, curr_pt);
	}

	GED_DB_PUT_INTERN(gedp, dp, &intern, BRLCAD_ERROR);
    }

    rt_db_free_internal(&intern);
    return BRLCAD_OK;
}


struct wdb_metaball_pnt *
_ged_metaball_delete_pnt(struct wdb_metaball_pnt *mbp)
{
    struct wdb_metaball_pnt *next;
    struct wdb_metaball_pnt *prev;
    struct wdb_metaball_pnt *head;

    BU_CKMAG(mbp, WDB_METABALLPT_MAGIC, "metaball point");

    /* Find the head */
    head = mbp;
    while (head->l.magic != BU_LIST_HEAD_MAGIC)
	head = BU_LIST_NEXT(wdb_metaball_pnt, &head->l);

    next = BU_LIST_NEXT(wdb_metaball_pnt, &mbp->l);
    if (next->l.magic == BU_LIST_HEAD_MAGIC)
	next = (struct wdb_metaball_pnt *)NULL;

    prev = BU_LIST_PREV(wdb_metaball_pnt, &mbp->l);
    if (prev->l.magic == BU_LIST_HEAD_MAGIC)
	prev = (struct wdb_metaball_pnt *)NULL;

    if (!prev && !next) {
	return mbp;
    }

    BU_LIST_DEQUEUE(&mbp->l);

    BU_PUT(mbp, struct wdb_metaball_pnt);

    if (prev)
	return prev;
    else
	return next;

}


int
ged_metaball_delete_pnt_core(struct ged *gedp, int argc, const char *argv[])
{
    struct directory *dp;
    struct rt_db_internal intern;
    struct wdb_metaball_pnt *mbp;
    struct rt_metaball_internal *mbip;
    int pt_i;
    const char *last;

    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    /* initialize result */
    bu_vls_trunc(gedp->ged_result_str, 0);

    /* must be wanting help */
    if (argc == 1) {
	ged_cmd_help_append(gedp->ged_result_str, argv[0], argv[0]);
	return GED_HELP;
    }

    if (bu_arg_schema_parse_complete(&metaball_delete_schema, NULL,
	gedp->ged_result_str, argc - 1, argv + 1) < 0) {
	ged_cmd_help_append(gedp->ged_result_str, argv[0], argv[0]);
	return BRLCAD_ERROR;
    }
    if (argc != 3) {
	ged_cmd_help_append(gedp->ged_result_str, argv[0], argv[0]);
	return BRLCAD_ERROR;
    }

    if ((last = strrchr(argv[1], '/')) == NULL)
	last = argv[1];
    else
	++last;

    if (last[0] == '\0') {
	bu_vls_printf(gedp->ged_result_str, "%s: illegal input - %s", argv[0], argv[1]);
	return BRLCAD_ERROR;
    }

    dp = db_lookup(gedp->dbip, last, LOOKUP_QUIET);
    if (dp == RT_DIR_NULL) {
	bu_vls_printf(gedp->ged_result_str, "%s: failed to find %s", argv[0], argv[1]);
	return BRLCAD_ERROR;
    }


    if (!bu_arg_integer_from_str(NULL, &pt_i, argv[2], 0)) {
	bu_vls_printf(gedp->ged_result_str, "%s: bad metaball point index - %s", argv[0], argv[2]);
	return BRLCAD_ERROR;
    }

    if (rt_db_get_internal(&intern, dp, gedp->dbip, (fastf_t *)NULL) < 0) {
	bu_vls_printf(gedp->ged_result_str, "%s: failed to get internal for %s", argv[0], argv[1]);
	return BRLCAD_ERROR;
    }

    if (intern.idb_major_type != DB5_MAJORTYPE_BRLCAD ||
	intern.idb_minor_type != DB5_MINORTYPE_BRLCAD_METABALL) {
	bu_vls_printf(gedp->ged_result_str, "%s is not a METABALL", argv[1]);
	rt_db_free_internal(&intern);

	return BRLCAD_ERROR;
    }

    mbip = (struct rt_metaball_internal *)intern.idb_ptr;
    if ((mbp = rt_metaball_get_pt_i(mbip, pt_i)) == (struct wdb_metaball_pnt *)NULL) {
	rt_db_free_internal(&intern);
	bu_vls_printf(gedp->ged_result_str, "%s: bad metaball point index - %s", argv[0], argv[2]);
	return BRLCAD_ERROR;
    }

    if (_ged_metaball_delete_pnt(mbp) == mbp) {
	rt_db_free_internal(&intern);
	bu_vls_printf(gedp->ged_result_str, "%s: cannot delete last metaball point %d", argv[0], pt_i);
	return BRLCAD_ERROR;
    }

    GED_DB_PUT_INTERN(gedp, dp, &intern, BRLCAD_ERROR);

    rt_db_free_internal(&intern);
    return BRLCAD_OK;
}


int
ged_metaball_move_pnt_core(struct ged *gedp, int argc, const char *argv[])
{
    struct directory *dp;
    static const char *usage = "[-r] metaball seg_i pt  |  -S metaball scale_factor";
    struct rt_db_internal intern;
    struct wdb_metaball_pnt *mbp;
    struct rt_metaball_internal *mbip;
    mat_t mat;
    point_t mb_pt;
    double scan[3];
    int seg_i;
    int rflag = 0;
    const char *last;
    struct metaball_move_args options = {0};

    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    /* initialize result */
    bu_vls_trunc(gedp->ged_result_str, 0);

    /* must be wanting help */
    if (argc == 1) {
	ged_cmd_help_append(gedp->ged_result_str, argv[0], argv[0]);
	return GED_HELP;
    }

    /* whole-object uniform scale mode: "-S metaball scale_factor".
     * This is a self-contained branch that scales every control point about
     * the metaball centroid and scales each point's field_strength; it does
     * not fall through to the point-move logic below.
     *
     * TODO: this and the others need to be proper subcommands of a
     * metaball command.
     */
    if (argc >= 2 && BU_STR_EQUAL(argv[1], "-S")) {
	struct wdb_metaball_pnt *mbpp;
	double sf;
	point_t sum = VINIT_ZERO;
	point_t centroid = VINIT_ZERO;
	point_t d;
	long count = 0;

	if (argc != 4) {
	    bu_vls_printf(gedp->ged_result_str, "Usage: %s %s", argv[0], usage);
	    return BRLCAD_ERROR;
	}

	if (sscanf(argv[3], "%lf", &sf) != 1 || sf <= SQRT_SMALL_FASTF) {
	    bu_vls_printf(gedp->ged_result_str, "%s: bad scale factor - %s", argv[0], argv[3]);
	    return BRLCAD_ERROR;
	}

	if ((last = strrchr(argv[2], '/')) == NULL)
	    last = argv[2];
	else
	    ++last;

	if (last[0] == '\0') {
	    bu_vls_printf(gedp->ged_result_str, "%s: illegal input - %s", argv[0], argv[2]);
	    return BRLCAD_ERROR;
	}

	dp = db_lookup(gedp->dbip, last, LOOKUP_QUIET);
	if (dp == RT_DIR_NULL) {
	    bu_vls_printf(gedp->ged_result_str, "%s: failed to find %s", argv[0], argv[2]);
	    return BRLCAD_ERROR;
	}

	if (rt_db_get_internal(&intern, dp, gedp->dbip, (fastf_t *)NULL) < 0) {
	    bu_vls_printf(gedp->ged_result_str, "%s: failed to get internal for %s", argv[0], argv[2]);
	    return BRLCAD_ERROR;
	}

	if (intern.idb_major_type != DB5_MAJORTYPE_BRLCAD ||
	    intern.idb_minor_type != DB5_MINORTYPE_BRLCAD_METABALL) {
	    bu_vls_printf(gedp->ged_result_str, "%s is not a METABALL", argv[2]);
	    rt_db_free_internal(&intern);
	    return BRLCAD_ERROR;
	}

	mbip = (struct rt_metaball_internal *)intern.idb_ptr;

	/* first pass: accumulate centroid (mean of all control-point coords) */
	for (BU_LIST_FOR(mbpp, wdb_metaball_pnt, &mbip->metaball_ctrl_head)) {
	    VADD2(sum, sum, mbpp->coord);
	    ++count;
	}

	if (count <= 0) {
	    bu_vls_printf(gedp->ged_result_str, "%s: metaball %s has no control points", argv[0], argv[2]);
	    rt_db_free_internal(&intern);
	    return BRLCAD_ERROR;
	}

	VSCALE(centroid, sum, 1.0 / (fastf_t)count);

	/* second pass: uniformly scale each coord about the centroid and scale
	 * field_strength; threshold, blobbiness and coord2 are left unchanged.
	 */
	for (BU_LIST_FOR(mbpp, wdb_metaball_pnt, &mbip->metaball_ctrl_head)) {
	    VSUB2(d, mbpp->coord, centroid);
	    VSCALE(d, d, sf);
	    VADD2(mbpp->coord, centroid, d);
	    mbpp->field_strength *= sf;
	}

	GED_DB_PUT_INTERN(gedp, dp, &intern, BRLCAD_ERROR);

	rt_db_free_internal(&intern);
	return BRLCAD_OK;
    }

    if (argc < 4 || 5 < argc) {
	ged_cmd_help_append(gedp->ged_result_str, argv[0], argv[0]);
	return BRLCAD_ERROR;
    }

    if (options.relative) {
	rflag = 1;
	--argc;
	++argv;
    }

    if ((last = strrchr(argv[1], '/')) == NULL)
	last = argv[1];
    else
	++last;

    if (last[0] == '\0') {
	bu_vls_printf(gedp->ged_result_str, "%s: illegal input - %s", argv[0], argv[1]);
	return BRLCAD_ERROR;
    }

    dp = db_lookup(gedp->dbip, last, LOOKUP_QUIET);
    if (dp == RT_DIR_NULL) {
	bu_vls_printf(gedp->ged_result_str, "%s: failed to find %s", argv[0], argv[1]);
	return BRLCAD_ERROR;
    }

    if (!bu_arg_integer_from_str(NULL, &seg_i, argv[2], 0)) {
	bu_vls_printf(gedp->ged_result_str, "%s: bad metaball point index - %s", argv[0], argv[2]);
	return BRLCAD_ERROR;
    }

	{
	fastf_t parsed[3] = {0.0, 0.0, 0.0};
	const char *point_argv[1] = {argv[3]};
	if (bu_arg_vector3_from_argv(parsed, 1, point_argv) != 1) {
	bu_vls_printf(gedp->ged_result_str, "%s: bad point - %s", argv[0], argv[3]);
	return BRLCAD_ERROR;
	}
	for (size_t i = 0; i < 3; i++)
	    scan[i] = parsed[i];
    }
    VSCALE(mb_pt, scan, gedp->dbip->dbi_local2base);

    struct rt_wdb *wdbp = wdb_dbopen(gedp->dbip, RT_WDB_TYPE_DB_DEFAULT);
    if (wdb_import_from_path2(gedp->ged_result_str, &intern, argv[1], wdbp, mat) == BRLCAD_ERROR) {
	return BRLCAD_ERROR;
    }

    if (intern.idb_major_type != DB5_MAJORTYPE_BRLCAD ||
	intern.idb_minor_type != DB5_MINORTYPE_BRLCAD_METABALL) {
	bu_vls_printf(gedp->ged_result_str, "Object not a METABALL");
	rt_db_free_internal(&intern);

	return BRLCAD_ERROR;
    }

    mbip = (struct rt_metaball_internal *)intern.idb_ptr;
    if ((mbp = rt_metaball_get_pt_i(mbip, seg_i)) == (struct wdb_metaball_pnt *)NULL) {
	rt_db_free_internal(&intern);
	bu_vls_printf(gedp->ged_result_str, "%s: bad metaball point index - %s", argv[0], argv[2]);
	return BRLCAD_ERROR;
    }

    if (rflag) {
	VADD2(mb_pt, mb_pt, mbp->coord);
    }

    VMOVE(mbp->coord, mb_pt);

    {
	mat_t invmat;
	struct wdb_metaball_pnt *curr_mbp;
	point_t curr_pt;

	bn_mat_inv(invmat, mat);
	for (BU_LIST_FOR(curr_mbp, wdb_metaball_pnt, &mbip->metaball_ctrl_head)) {
	    MAT4X3PNT(curr_pt, invmat, curr_mbp->coord);
	    VMOVE(curr_mbp->coord, curr_pt);
	}

	GED_DB_PUT_INTERN(gedp, dp, &intern, BRLCAD_ERROR);
    }

    rt_db_free_internal(&intern);
    return BRLCAD_OK;
}


#include "../include/plugin.h"

#define GED_METABALL_COMMANDS(X, XID) \
    X(find_metaball_pnt, ged_find_metaball_pnt_core, GED_CMD_DEFAULT, NULL) \
    X(metaball_delete_pnt, ged_metaball_delete_pnt_core, GED_CMD_DEFAULT, &metaball_delete_schema) \
    X(metaball_move_pnt, ged_metaball_move_pnt_core, GED_CMD_DEFAULT, &metaball_move_schema) \
    X(mouse_move_metaball_pnt, ged_metaball_move_pnt_core, GED_CMD_DEFAULT, &mouse_move_metaball_schema) \
    X(mouse_add_metaball_pnt, ged_metaball_add_pnt_core, GED_CMD_DEFAULT, &mouse_add_metaball_schema) \

GED_DECLARE_COMMAND_SET_WITH_NATIVE_SCHEMA(GED_METABALL_COMMANDS)
GED_DECLARE_PLUGIN_MANIFEST_WITH_NATIVE_SCHEMA("libged_metaball", 1, GED_METABALL_COMMANDS)

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
