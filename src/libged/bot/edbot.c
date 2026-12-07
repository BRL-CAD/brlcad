/*                        E D B O T . C
 * BRL-CAD
 *
 * Copyright (c) 1995-2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */
/** @file libged/edbot.c
 *
 */

#include "common.h"

#include <math.h>
#include <string.h>

#include "bu/arg.h"
#include "vmath.h"
#include "nmg.h"
#include "rt/geom.h"
#include "ged.h"
#include "wdb.h"

#include "../ged_private.h"


struct edbot_help_args {
    int print_help;
};

static const struct bu_arg_option edbot_help_options[] = {
    BU_ARG_FLAG("h", "help", struct edbot_help_args, print_help,
	"Print command help"),
    BU_ARG_OPTION_NULL
};
static const struct bu_arg_operand get_bot_edges_operands[] = {
    BU_ARG_OPERAND("bot", BU_ARG_VALUE_DB_PATH, 1, 1,
	"BoT object or path", "ged.db_path"),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_operand find_bot_operands[] = {
    BU_ARG_OPERAND("bot", BU_ARG_VALUE_DB_PATH, 1, 1,
	"BoT object or path", "ged.db_path"),
    BU_ARG_OPERAND("view_xyz", BU_ARG_VALUE_VECTOR, 1, 1,
	"Packed view-space XYZ coordinate", "ged.vector"),
    BU_ARG_OPERAND_NULL
};
const struct bu_arg_schema ged_get_bot_edges_schema = BU_ARG_SCHEMA(
    "get_bot_edges", "List BoT edges", edbot_help_options,
    get_bot_edges_operands, BU_ARG_PARSE_INTERSPERSED,
    BU_ARG_SCHEMA_META_HELP(NULL, NULL, NULL, NULL, NULL));
const struct bu_arg_schema ged_find_bot_edge_schema = BU_ARG_SCHEMA(
    "find_bot_edge", "Find the nearest BoT edge", edbot_help_options,
    find_bot_operands, BU_ARG_PARSE_INTERSPERSED,
    BU_ARG_SCHEMA_META_HELP(NULL, NULL, NULL, NULL, NULL));
const struct bu_arg_schema ged_find_bot_pnt_schema = BU_ARG_SCHEMA(
    "find_bot_pnt", "Find the nearest BoT vertex", edbot_help_options,
    find_bot_operands, BU_ARG_PARSE_INTERSPERSED,
    BU_ARG_SCHEMA_META_HELP(NULL, NULL, NULL, NULL, NULL));

struct edbot_move_args {
    int relative;
};

static const struct bu_arg_option edbot_move_options[] = {
    BU_ARG_FLAG("r", NULL, struct edbot_move_args, relative,
	"Interpret the point as a relative displacement"),
    BU_ARG_OPTION_NULL
};
static const struct bu_arg_operand bot_edge_split_operands[] = {
    BU_ARG_OPERAND("bot", BU_ARG_VALUE_DB_PATH, 1, 1,
	"BoT object or path", "ged.db_path"),
    BU_ARG_OPERAND("edge", BU_ARG_VALUE_STRING, 1, 1,
	"Packed pair of vertex indices", NULL),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_operand bot_face_split_operands[] = {
    BU_ARG_OPERAND("bot", BU_ARG_VALUE_DB_PATH, 1, 1,
	"BoT object or path", "ged.db_path"),
    BU_ARG_OPERAND("face", BU_ARG_VALUE_INTEGER, 1, 1,
	"Face index", NULL),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_operand bot_move_pnt_operands[] = {
    BU_ARG_OPERAND("bot", BU_ARG_VALUE_DB_PATH, 1, 1,
	"BoT object or path", "ged.db_path"),
    BU_ARG_OPERAND("vertex", BU_ARG_VALUE_INTEGER, 1, 1,
	"Vertex index", NULL),
    BU_ARG_OPERAND("point", BU_ARG_VALUE_VECTOR, 1, 1,
	"Packed XYZ point", "ged.vector"),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_operand bot_move_pnts_operands[] = {
    BU_ARG_OPERAND("bot", BU_ARG_VALUE_DB_PATH, 1, 1,
	"BoT object or path", "ged.db_path"),
    BU_ARG_OPERAND("vector", BU_ARG_VALUE_VECTOR, 1, 1,
	"Packed XYZ displacement", "ged.vector"),
    BU_ARG_OPERAND("vertices", BU_ARG_VALUE_INTEGER, 1, BU_ARG_COUNT_UNLIMITED,
	"Vertex indices", NULL),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_schema bot_edge_split_schema = {
    "bot_edge_split", "Split a BoT edge", NULL, bot_edge_split_operands,
    BU_ARG_PARSE_STOP_AT_FIRST_OPERAND, BU_ARG_SCHEMA_CONSTRAINTS(NULL, NULL)
};
static const struct bu_arg_schema bot_face_split_schema = {
    "bot_face_split", "Split a BoT face", NULL, bot_face_split_operands,
    BU_ARG_PARSE_STOP_AT_FIRST_OPERAND, BU_ARG_SCHEMA_CONSTRAINTS(NULL, NULL)
};
static const struct bu_arg_schema bot_move_pnt_schema = {
    "bot_move_pnt", "Move one BoT vertex", edbot_move_options,
    bot_move_pnt_operands, BU_ARG_PARSE_STOP_AT_FIRST_OPERAND,
    BU_ARG_SCHEMA_CONSTRAINTS(NULL, NULL)
};
static const struct bu_arg_schema bot_move_pnts_schema = {
    "bot_move_pnts", "Move one or more BoT vertices", NULL,
    bot_move_pnts_operands, BU_ARG_PARSE_STOP_AT_FIRST_OPERAND,
    BU_ARG_SCHEMA_CONSTRAINTS(NULL, NULL)
};

static void
edbot_schema_usage(struct bu_vls *result, const struct bu_arg_schema *schema,
	const char *cmd, const char *UNUSED(syntax))
{
    char *help = bu_arg_schema_help(schema, cmd);

    if (help) {
	bu_vls_sprintf(result, "%s", help);
	bu_free(help, "help str");
    }
}

int
ged_bot_edge_split(struct ged *gedp, int argc, const char *argv[])
{
    struct directory *dp;
    struct rt_db_internal intern;
    struct rt_bot_internal *botip;
    mat_t mat;
    char *last;
    size_t v1_i;
    size_t v2_i;
    size_t last_fi;
    size_t last_vi;
    size_t save_vi;
    size_t i;
    point_t new_pt;

    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    /* initialize result */
    bu_vls_trunc(gedp->ged_result_str, 0);

    /* must be wanting help */
    if (argc == 1) {
	edbot_schema_usage(gedp->ged_result_str, &bot_edge_split_schema,
	    argv[0], NULL);
	return GED_HELP;
    }

    if (argc != 3) {
	edbot_schema_usage(gedp->ged_result_str, &bot_edge_split_schema,
	    argv[0], NULL);
	return BRLCAD_ERROR;
    }

    if ((last = strrchr(argv[1], '/')) == NULL)
	last = (char *)argv[1];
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

    if (bu_sscanf(argv[2], "%zu %zu", &v1_i, &v2_i) != 2) {
	bu_vls_printf(gedp->ged_result_str, "%s: bad bot edge - %s", argv[0], argv[2]);
	return BRLCAD_ERROR;
    }

    struct rt_wdb *wdbp = wdb_dbopen(gedp->dbip, RT_WDB_TYPE_DB_DEFAULT);
    if (wdb_import_from_path2(gedp->ged_result_str, &intern, last, wdbp, mat) & BRLCAD_ERROR) {
	bu_vls_printf(gedp->ged_result_str, "%s: failed to find %s", argv[0], argv[1]);
	return BRLCAD_ERROR;
    }

    if (intern.idb_major_type != DB5_MAJORTYPE_BRLCAD ||
	intern.idb_minor_type != DB5_MINORTYPE_BRLCAD_BOT) {
	bu_vls_printf(gedp->ged_result_str, "Object is not a BOT");
	rt_db_free_internal(&intern);

	return BRLCAD_ERROR;
    }

    botip = (struct rt_bot_internal *)intern.idb_ptr;
    last_fi = botip->num_faces;
    last_vi = botip->num_vertices;

    if (v1_i >= botip->num_vertices || v2_i >= botip->num_vertices) {
	bu_vls_printf(gedp->ged_result_str, "%s: bad bot edge - %s", argv[0], argv[2]);
	rt_db_free_internal(&intern);
	return BRLCAD_ERROR;
    }

    /*
     * Create the new point, modify all faces (should only be two)
     * that share the specified edge and hook in the two extra faces.
     */

    /* First, create some space */
    botip->num_vertices++;
    botip->num_faces += 2;
    botip->vertices = (fastf_t *)bu_realloc((void *)botip->vertices, botip->num_vertices*3*sizeof(fastf_t), "realloc bot vertices");
    botip->faces = (int *)bu_realloc((void *)botip->faces, botip->num_faces*3*sizeof(int), "realloc bot faces");

    /* Create the new point. We're using the average of the edge's points */
    VADD2(new_pt, &botip->vertices[v1_i*3], &botip->vertices[v2_i*3]);
    VSCALE(new_pt, new_pt, 0.5);

    /* Add the new point to the last position in the list of vertices. */
    VMOVE(&botip->vertices[last_vi*3], new_pt);

    /* Update faces associated with the specified edge */
    for (i = 0; i < last_fi; ++i) {
	if (((size_t)botip->faces[i*3] == v1_i && (size_t)botip->faces[i*3+1] == v2_i) ||
	    ((size_t)botip->faces[i*3] == v2_i && (size_t)botip->faces[i*3+1] == v1_i)) {

	    save_vi = botip->faces[i*3+1];
	    botip->faces[i*3+1] = last_vi;

	    /* Initialize a new face */
	    botip->faces[last_fi*3] = last_vi;
	    botip->faces[last_fi*3+1] = save_vi;
	    botip->faces[last_fi*3+2] = botip->faces[i*3+2];

	    ++last_fi;
	} else if (((size_t)botip->faces[i*3] == v1_i && (size_t)botip->faces[i*3+2] == v2_i) ||
		   ((size_t)botip->faces[i*3] == v2_i && (size_t)botip->faces[i*3+2] == v1_i)) {
	    save_vi = botip->faces[i*3];
	    botip->faces[i*3] = last_vi;

	    /* Initialize a new face */
	    botip->faces[last_fi*3] = last_vi;
	    botip->faces[last_fi*3+1] = save_vi;
	    botip->faces[last_fi*3+2] = botip->faces[i*3+1];

	    ++last_fi;
	} else if (((size_t)botip->faces[i*3+1] == v1_i && (size_t)botip->faces[i*3+2] == v2_i) ||
		   ((size_t)botip->faces[i*3+1] == v2_i && (size_t)botip->faces[i*3+2] == v1_i)) {
	    save_vi = botip->faces[i*3+2];
	    botip->faces[i*3+2] = last_vi;

	    /* Initialize a new face */
	    botip->faces[last_fi*3] = botip->faces[i*3];
	    botip->faces[last_fi*3+1] = last_vi;
	    botip->faces[last_fi*3+2] = save_vi;

	    ++last_fi;
	}

	if (last_fi >= botip->num_faces)
	    break;
    }

    GED_DB_PUT_INTERN(gedp, dp, &intern, BRLCAD_ERROR);
    rt_db_free_internal(&intern);
    return BRLCAD_OK;
}


int
ged_bot_face_split(struct ged *gedp, int argc, const char *argv[])
{
    struct directory *dp;
    static fastf_t sf = 1.0 / 3.0;
    struct rt_db_internal intern;
    struct rt_bot_internal *botip;
    mat_t mat;
    char *last;
    size_t face_i;
    size_t last_vi;
    size_t save_vi;
    point_t new_pt;

    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    /* initialize result */
    bu_vls_trunc(gedp->ged_result_str, 0);

    /* must be wanting help */
    if (argc == 1) {
	edbot_schema_usage(gedp->ged_result_str, &bot_face_split_schema,
	    argv[0], NULL);
	return GED_HELP;
    }

    if (argc != 3) {
	edbot_schema_usage(gedp->ged_result_str, &bot_face_split_schema,
	    argv[0], NULL);
	return BRLCAD_ERROR;
    }

    if ((last = strrchr(argv[1], '/')) == NULL)
	last = (char *)argv[1];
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

    if (bu_sscanf(argv[2], "%zu", &face_i) != 1) {
	bu_vls_printf(gedp->ged_result_str, "%s: bad bot vertex index - %s", argv[0], argv[2]);
	return BRLCAD_ERROR;
    }

    struct rt_wdb *wdbp = wdb_dbopen(gedp->dbip, RT_WDB_TYPE_DB_DEFAULT);
    if (wdb_import_from_path2(gedp->ged_result_str, &intern, last, wdbp, mat) == BRLCAD_ERROR) {
	bu_vls_printf(gedp->ged_result_str, "%s: failed to find %s", argv[0], argv[1]);
	return BRLCAD_ERROR;
    }

    if (intern.idb_major_type != DB5_MAJORTYPE_BRLCAD ||
	intern.idb_minor_type != DB5_MINORTYPE_BRLCAD_BOT) {
	bu_vls_printf(gedp->ged_result_str, "Object is not a BOT");
	rt_db_free_internal(&intern);

	return BRLCAD_ERROR;
    }

    botip = (struct rt_bot_internal *)intern.idb_ptr;
    last_vi = botip->num_vertices;

    if (face_i >= botip->num_faces) {
	bu_vls_printf(gedp->ged_result_str, "%s: bad bot face index - %s", argv[0], argv[2]);
	rt_db_free_internal(&intern);
	return BRLCAD_ERROR;
    }

    /* Create the new point, modify face_i and hook in the two extra faces */
    /* First, create some space */
    botip->num_vertices++;
    botip->num_faces += 2;
    botip->vertices = (fastf_t *)bu_realloc((void *)botip->vertices, botip->num_vertices*3*sizeof(fastf_t), "realloc bot vertices");
    botip->faces = (int *)bu_realloc((void *)botip->faces, botip->num_faces*3*sizeof(int), "realloc bot faces");

    /* Create the new point. For the moment, we're using the average of the face_i's points */
    VADD3(new_pt,
	  &botip->vertices[botip->faces[face_i*3]*3],
	  &botip->vertices[botip->faces[face_i*3+1]*3],
	  &botip->vertices[botip->faces[face_i*3+2]*3]);
    VSCALE(new_pt, new_pt, sf);

    /* Add the new point to the last position in the list of vertices. */
    VMOVE(&botip->vertices[last_vi*3], new_pt);

    /* Update face_i */
    save_vi = botip->faces[face_i*3+2];
    botip->faces[face_i*3+2] = last_vi;

    /* Initialize the two new faces */
    botip->faces[(botip->num_faces-2)*3] = botip->faces[face_i*3+1];
    botip->faces[(botip->num_faces-2)*3+1] = save_vi;
    botip->faces[(botip->num_faces-2)*3+2] = last_vi;
    botip->faces[(botip->num_faces-1)*3] = save_vi;
    botip->faces[(botip->num_faces-1)*3+1] = botip->faces[face_i*3];
    botip->faces[(botip->num_faces-1)*3+2] = last_vi;

    bu_vls_printf(gedp->ged_result_str, "%zu", last_vi);

    GED_DB_PUT_INTERN(gedp, dp, &intern, BRLCAD_ERROR);
    rt_db_free_internal(&intern);
    return BRLCAD_OK;
}

int
ged_get_bot_edges_core(struct ged *gedp, int argc, const char *argv[])
{
    struct rt_db_internal intern;
    struct rt_bot_internal *botip;
    mat_t mat;
    size_t edge_count;
    size_t *edge_list;
    struct edbot_help_args args = {0};
    const char *cmd;
    int operand_index;

    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    /* initialize result */
    bu_vls_trunc(gedp->ged_result_str, 0);

    cmd = argv[0];
    argc--; argv++;
    if (!argc) {
	edbot_schema_usage(gedp->ged_result_str, &ged_get_bot_edges_schema, cmd, "bot");
	return GED_HELP;
    }

    operand_index = bu_arg_schema_parse_complete(&ged_get_bot_edges_schema,
	&args, gedp->ged_result_str, argc, argv);
    if (operand_index < 0) {
	edbot_schema_usage(gedp->ged_result_str, &ged_get_bot_edges_schema, cmd, "bot");
	return BRLCAD_ERROR;
    }
    if (args.print_help) {
	edbot_schema_usage(gedp->ged_result_str, &ged_get_bot_edges_schema, cmd, "bot");
	return GED_HELP;
    }
    argc -= operand_index;
    argv += operand_index;

    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);

    struct rt_wdb *wdbp = wdb_dbopen(gedp->dbip, RT_WDB_TYPE_DB_DEFAULT);
    if (wdb_import_from_path2(gedp->ged_result_str, &intern, argv[0], wdbp, mat) == BRLCAD_ERROR) {
	bu_vls_printf(gedp->ged_result_str, "%s: failed to find %s", cmd, argv[0]);
	return BRLCAD_ERROR;
    }

    if (intern.idb_major_type != DB5_MAJORTYPE_BRLCAD ||
	intern.idb_minor_type != DB5_MINORTYPE_BRLCAD_BOT) {
	bu_vls_printf(gedp->ged_result_str, "Object is not a BOT");
	rt_db_free_internal(&intern);

	return BRLCAD_ERROR;
    }

    botip = (struct rt_bot_internal *)intern.idb_ptr;
    if ((edge_count = rt_bot_get_edge_list(botip, &edge_list)) > 0) {
	size_t i;

	for (i = 0; i < edge_count; i++)
	    bu_vls_printf(gedp->ged_result_str, "{%zu %zu} ", edge_list[i*2], edge_list[i*2+1]);

	bu_free(edge_list, "bot edge list");
    }

    rt_db_free_internal(&intern);
    return BRLCAD_OK;
}


int
ged_bot_move_pnt(struct ged *gedp, int argc, const char *argv[])
{
    struct directory *dp;
    struct rt_db_internal intern;
    struct rt_bot_internal *botip;
    mat_t mat;
    size_t vertex_i;
    int rflag = 0;
    char *last;

    /* must be double for scanf */
    double pt[ELEMENTS_PER_POINT];

    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    /* initialize result */
    bu_vls_trunc(gedp->ged_result_str, 0);

    /* must be wanting help */
    if (argc == 1) {
	edbot_schema_usage(gedp->ged_result_str, &bot_move_pnt_schema,
	    argv[0], NULL);
	return GED_HELP;
    }

    if (argc < 4 || 5 < argc) {
	edbot_schema_usage(gedp->ged_result_str, &bot_move_pnt_schema,
	    argv[0], NULL);
	return BRLCAD_ERROR;
    }

    if (argc == 5) {
	if (argv[1][0] != '-' || argv[1][1] != 'r' || argv[1][2] != '\0') {
	    edbot_schema_usage(gedp->ged_result_str, &bot_move_pnt_schema,
		argv[0], NULL);
	    return BRLCAD_ERROR;
	}

	rflag = 1;
	--argc;
	++argv;
    }

    if ((last = strrchr(argv[1], '/')) == NULL)
	last = (char *)argv[1];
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

    if (bu_sscanf(argv[2], "%zu", &vertex_i) != 1) {
	bu_vls_printf(gedp->ged_result_str, "%s: bad bot vertex index - %s", argv[0], argv[2]);
	return BRLCAD_ERROR;
    }

    if (bu_sscanf(argv[3], "%lf %lf %lf", &pt[X], &pt[Y], &pt[Z]) != 3) {
	bu_vls_printf(gedp->ged_result_str, "%s: bad point - %s", argv[0], argv[3]);
	return BRLCAD_ERROR;
    }

    VSCALE(pt, pt, gedp->dbip->dbi_local2base);

    struct rt_wdb *wdbp = wdb_dbopen(gedp->dbip, RT_WDB_TYPE_DB_DEFAULT);
    if (wdb_import_from_path2(gedp->ged_result_str, &intern, argv[1], wdbp, mat) == BRLCAD_ERROR) {
	bu_vls_printf(gedp->ged_result_str, "%s: failed to find %s", argv[0], argv[1]);
	return BRLCAD_ERROR;
    }

    if (intern.idb_major_type != DB5_MAJORTYPE_BRLCAD ||
	intern.idb_minor_type != DB5_MINORTYPE_BRLCAD_BOT) {
	bu_vls_printf(gedp->ged_result_str, "Object is not a BOT");
	rt_db_free_internal(&intern);

	return BRLCAD_ERROR;
    }

    botip = (struct rt_bot_internal *)intern.idb_ptr;

    if (vertex_i >= botip->num_vertices) {
	bu_vls_printf(gedp->ged_result_str, "%s: bad bot vertex index - %s", argv[0], argv[2]);
	rt_db_free_internal(&intern);
	return BRLCAD_ERROR;
    }

    if (rflag) {
	VADD2(&botip->vertices[vertex_i*3], pt, &botip->vertices[vertex_i*3]);
    } else {
	VMOVE(&botip->vertices[vertex_i*3], pt);
    }

    {
	mat_t invmat;
	point_t curr_pt;
	size_t idx;

	bn_mat_inv(invmat, mat);
	for (idx = 0; idx < botip->num_vertices; idx++) {
	    MAT4X3PNT(curr_pt, invmat, &botip->vertices[idx*3]);
	    VMOVE(&botip->vertices[idx*3], curr_pt);
	}
    }

    GED_DB_PUT_INTERN(gedp, dp, &intern, BRLCAD_ERROR);
    rt_db_free_internal(&intern);

    return BRLCAD_OK;
}


int
ged_bot_move_pnts(struct ged *gedp, int argc, const char *argv[])
{
    struct directory *dp;
    struct rt_db_internal intern;
    struct rt_bot_internal *botip;
    mat_t mat;
    register int i;
    size_t vertex_i;
    char *last;

    /* must be double for scanf */
    double vec[ELEMENTS_PER_VECT];

    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    /* initialize result */
    bu_vls_trunc(gedp->ged_result_str, 0);

    /* must be wanting help */
    if (argc == 1) {
	edbot_schema_usage(gedp->ged_result_str, &bot_move_pnts_schema,
	    argv[0], NULL);
	return GED_HELP;
    }

    if (argc < 4) {
	edbot_schema_usage(gedp->ged_result_str, &bot_move_pnts_schema,
	    argv[0], NULL);
	return BRLCAD_ERROR;
    }

    if ((last = strrchr(argv[1], '/')) == NULL)
	last = (char *)argv[1];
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

    if (bu_sscanf(argv[2], "%lf %lf %lf", &vec[X], &vec[Y], &vec[Z]) != 3) {
	bu_vls_printf(gedp->ged_result_str, "%s: bad vector - %s", argv[0], argv[2]);
	return BRLCAD_ERROR;
    }

    VSCALE(vec, vec, gedp->dbip->dbi_local2base);

    struct rt_wdb *wdbp = wdb_dbopen(gedp->dbip, RT_WDB_TYPE_DB_DEFAULT);
    if (wdb_import_from_path2(gedp->ged_result_str, &intern, argv[1], wdbp, mat) == BRLCAD_ERROR) {
	bu_vls_printf(gedp->ged_result_str, "%s: failed to find %s", argv[0], argv[1]);
	return BRLCAD_ERROR;
    }

    if (intern.idb_major_type != DB5_MAJORTYPE_BRLCAD ||
	intern.idb_minor_type != DB5_MINORTYPE_BRLCAD_BOT) {
	bu_vls_printf(gedp->ged_result_str, "Object is not a BOT");
	rt_db_free_internal(&intern);

	return BRLCAD_ERROR;
    }

    botip = (struct rt_bot_internal *)intern.idb_ptr;

    for (i = 3; i < argc; ++i) {
	if (bu_sscanf(argv[i], "%zu", &vertex_i) != 1) {
	    bu_vls_printf(gedp->ged_result_str, "%s: bad bot vertex index - %s\n", argv[0], argv[i]);
	    continue;
	}

	if (vertex_i >= botip->num_vertices) {
	    bu_vls_printf(gedp->ged_result_str, "%s: bad bot vertex index - %s\n", argv[0], argv[i]);
	    continue;
	}

	VADD2(&botip->vertices[vertex_i*3], vec, &botip->vertices[vertex_i*3]);
    }

    {
	mat_t invmat;
	point_t curr_pt;
	size_t idx;

	bn_mat_inv(invmat, mat);
	for (idx = 0; idx < botip->num_vertices; idx++) {
	    MAT4X3PNT(curr_pt, invmat, &botip->vertices[idx*3]);
	    VMOVE(&botip->vertices[idx*3], curr_pt);
	}
    }

    GED_DB_PUT_INTERN(gedp, dp, &intern, BRLCAD_ERROR);
    rt_db_free_internal(&intern);

    return BRLCAD_OK;
}


int
ged_find_bot_edge_nearest_pnt_core(struct ged *gedp, int argc, const char *argv[])
{
    struct rt_db_internal intern;
    struct rt_bot_internal *botip;
    mat_t mat;
    int vi1, vi2;
    vect_t view;
    struct edbot_help_args args = {0};
    const char *cmd;
    int operand_index;

    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    /* initialize result */
    bu_vls_trunc(gedp->ged_result_str, 0);

    cmd = argv[0];
    argc--; argv++;
    if (!argc) {
	edbot_schema_usage(gedp->ged_result_str, &ged_find_bot_edge_schema, cmd,
	    "bot \"view_x view_y view_z\"");
	return GED_HELP;
    }

    operand_index = bu_arg_schema_parse_complete(&ged_find_bot_edge_schema,
	&args, gedp->ged_result_str, argc, argv);
    if (operand_index < 0) {
	edbot_schema_usage(gedp->ged_result_str, &ged_find_bot_edge_schema, cmd,
	    "bot \"view_x view_y view_z\"");
	return BRLCAD_ERROR;
    }
    if (args.print_help) {
	edbot_schema_usage(gedp->ged_result_str, &ged_find_bot_edge_schema, cmd,
	    "bot \"view_x view_y view_z\"");
	return GED_HELP;
    }
    argc -= operand_index;
    argv += operand_index;

    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_VIEW(gedp, BRLCAD_ERROR);

    bu_arg_vector3_from_argv(view, 1, argv + 1);

    struct rt_wdb *wdbp = wdb_dbopen(gedp->dbip, RT_WDB_TYPE_DB_DEFAULT);
    if (wdb_import_from_path2(gedp->ged_result_str, &intern, argv[0], wdbp, mat) == BRLCAD_ERROR) {
	bu_vls_printf(gedp->ged_result_str, "%s: failed to find %s", cmd, argv[0]);
	return BRLCAD_ERROR;
    }

    if (intern.idb_major_type != DB5_MAJORTYPE_BRLCAD ||
	intern.idb_minor_type != DB5_MINORTYPE_BRLCAD_BOT) {
	bu_vls_printf(gedp->ged_result_str, "Object is not a BOT");
	rt_db_free_internal(&intern);

	return BRLCAD_ERROR;
    }

    botip = (struct rt_bot_internal *)intern.idb_ptr;
    (void)rt_bot_find_e_nearest_pt2(&vi1, &vi2, botip, view, gedp->ged_gvp->gv_model2view);
    bu_vls_printf(gedp->ged_result_str, "%d %d", vi1, vi2);

    rt_db_free_internal(&intern);
    return BRLCAD_OK;
}

int
ged_find_bot_pnt_nearest_pnt_core(struct ged *gedp, int argc, const char *argv[])
{
    struct rt_db_internal intern;
    struct rt_bot_internal *botip;
    mat_t mat;
    int nearest_pt;
    vect_t view;
    struct edbot_help_args args = {0};
    const char *cmd;
    int operand_index;

    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    /* initialize result */
    bu_vls_trunc(gedp->ged_result_str, 0);

    cmd = argv[0];
    argc--; argv++;
    if (!argc) {
	edbot_schema_usage(gedp->ged_result_str, &ged_find_bot_pnt_schema, cmd,
	    "bot \"view_x view_y view_z\"");
	return GED_HELP;
    }

    operand_index = bu_arg_schema_parse_complete(&ged_find_bot_pnt_schema,
	&args, gedp->ged_result_str, argc, argv);
    if (operand_index < 0) {
	edbot_schema_usage(gedp->ged_result_str, &ged_find_bot_pnt_schema, cmd,
	    "bot \"view_x view_y view_z\"");
	return BRLCAD_ERROR;
    }
    if (args.print_help) {
	edbot_schema_usage(gedp->ged_result_str, &ged_find_bot_pnt_schema, cmd,
	    "bot \"view_x view_y view_z\"");
	return GED_HELP;
    }
    argc -= operand_index;
    argv += operand_index;

    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_VIEW(gedp, BRLCAD_ERROR);

    struct rt_wdb *wdbp = wdb_dbopen(gedp->dbip, RT_WDB_TYPE_DB_DEFAULT);
    if (wdb_import_from_path2(gedp->ged_result_str, &intern, argv[0], wdbp, mat) == BRLCAD_ERROR) {
	bu_vls_printf(gedp->ged_result_str, "%s: failed to find %s", cmd, argv[0]);
	return BRLCAD_ERROR;
    }

    if (intern.idb_major_type != DB5_MAJORTYPE_BRLCAD ||
	intern.idb_minor_type != DB5_MINORTYPE_BRLCAD_BOT) {
	bu_vls_printf(gedp->ged_result_str, "Object is not a BOT");
	rt_db_free_internal(&intern);

	return BRLCAD_ERROR;
    }

    botip = (struct rt_bot_internal *)intern.idb_ptr;
    bu_arg_vector3_from_argv(view, 1, argv + 1);

    nearest_pt = rt_bot_find_v_nearest_pt2(botip, view, gedp->ged_gvp->gv_model2view);
    bu_vls_printf(gedp->ged_result_str, "%d", nearest_pt);

    rt_db_free_internal(&intern);
    return BRLCAD_OK;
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
