/*                         B O T _ D E C I M A T E . C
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
/** @file libged/bot_decimate.c
 *
 * The bot_decimate command.
 *
 */

#include "common.h"

#include <stdlib.h>
#include <ctype.h>
#include <string.h>

#include "bu/arg.h"
#include "rt/geom.h"
#include "ged.h"


struct bot_decimate_args {
    int print_help;
    fastf_t max_chord_error;
    fastf_t max_normal_error;
    fastf_t min_edge_length;
    fastf_t feature_size;
};


static const struct bu_arg_option bot_decimate_schema_options[] = {
    BU_ARG_FLAG("h", "help", struct bot_decimate_args, print_help,
	"Print command help"),
    BU_ARG_VALUE_VALIDATE("c", NULL, struct bot_decimate_args,
	max_chord_error, BU_ARG_VALUE_NUMBER, bu_arg_nonnegative_number_validate, "error", "Maximum chord error"),
    BU_ARG_VALUE_VALIDATE("n", NULL, struct bot_decimate_args,
	max_normal_error, BU_ARG_VALUE_NUMBER, bu_arg_nonnegative_number_validate, "error", "Maximum normal error"),
    BU_ARG_VALUE_VALIDATE("e", NULL, struct bot_decimate_args,
	min_edge_length, BU_ARG_VALUE_NUMBER, bu_arg_nonnegative_number_validate, "length", "Minimum edge length"),
    BU_ARG_VALUE_VALIDATE("f", NULL, struct bot_decimate_args,
	feature_size, BU_ARG_VALUE_NUMBER, bu_arg_nonnegative_number_validate, "size", "Feature size for the GCT decimator"),
    BU_ARG_OPTION_NULL
};
static const struct bu_arg_operand bot_decimate_schema_operands[] = {
    BU_ARG_OPERAND("new_bot", BU_ARG_VALUE_STRING, 1, 1,
	"Name for the decimated BOT", NULL),
    BU_ARG_OPERAND("current_bot", BU_ARG_VALUE_DB_OBJECT, 1, 1,
	"Source BOT object", "ged.db_object"),
    BU_ARG_OPERAND_NULL
};


static const char * const bot_decimate_method_options[] = {
    "f", "c", "n", "e", NULL
};
static const char * const bot_decimate_feature_conflicts[] = {
    "f", "c", "n", "e", NULL
};
static const struct bu_arg_constraint bot_decimate_constraints[] = {
    BU_ARG_CONSTRAINT(BU_ARG_CONSTRAINT_OPTION_COUNT, BU_ARG_CONDITION_ALWAYS, bot_decimate_method_options, 1, 4,
	"select -f or one of -c, -n, and -e"),
    BU_ARG_CONSTRAINT(BU_ARG_CONSTRAINT_OPTION_CONFLICTS, BU_ARG_CONDITION_ALWAYS, bot_decimate_feature_conflicts, 0, 0,
	"-f may not be used with -c, -n, or -e"),
    BU_ARG_CONSTRAINT_NULL
};
const struct bu_arg_schema ged_bot_decimate_schema = BU_ARG_SCHEMA(
    "bot_decimate", "Reduce BOT triangle count", bot_decimate_schema_options,
    bot_decimate_schema_operands, BU_ARG_PARSE_OPTIONS_FIRST,
    BU_ARG_SCHEMA_META_HELP(NULL, bot_decimate_constraints, NULL, NULL, NULL));


int
ged_bot_decimate_core(struct ged *gedp, int argc, const char *argv[])
{
    struct rt_db_internal intern;
    struct rt_bot_internal *bot;
    struct directory *dp;
    struct bot_decimate_args args = {0, -1.0, -1.0, -1.0, -1.0};
    const char *cmdname;
    int operand_index;

    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_READ_ONLY(gedp, BRLCAD_ERROR);
    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    /* initialize result */
    bu_vls_trunc(gedp->ged_result_str, 0);

    /* must be wanting help */
    if (argc == 1) {
	ged_cmd_help_append(gedp->ged_result_str, "bot_decimate", argv[0]);
	return GED_HELP;
    }

    cmdname = argv[0];

    operand_index = bu_arg_schema_parse_complete(&ged_bot_decimate_schema,
	&args, gedp->ged_result_str, argc - 1, argv + 1);
    if (operand_index < 0) {
	ged_cmd_help_append(gedp->ged_result_str, "bot_decimate", argv[0]);
	return BRLCAD_ERROR;
    }
    argc -= operand_index + 1;
    argv += operand_index + 1;

    if (args.print_help) {
	ged_cmd_help_append(gedp->ged_result_str, "bot_decimate", cmdname);
	return GED_HELP;
	}

    /* make sure new solid does not already exist */
    GED_CHECK_EXISTS(gedp, argv[0], LOOKUP_QUIET, BRLCAD_ERROR);

    /* make sure current solid does exist */
    GED_DB_LOOKUP(gedp, dp, argv[1], LOOKUP_QUIET, BRLCAD_ERROR);

    /* import the current solid */
    RT_DB_INTERNAL_INIT(&intern);
    struct rt_wdb *wdbp = wdb_dbopen(gedp->dbip, RT_WDB_TYPE_DB_DEFAULT);
    GED_DB_GET_INTERN(gedp, &intern, dp, NULL, BRLCAD_ERROR);

    /* make sure this is a BOT solid */
    if (intern.idb_major_type != DB5_MAJORTYPE_BRLCAD || intern.idb_minor_type != DB5_MINORTYPE_BRLCAD_BOT) {
	bu_vls_printf(gedp->ged_result_str, "%s is not a BOT solid\n", argv[1]);
	rt_db_free_internal(&intern);
	return BRLCAD_ERROR;
    }

    bot = (struct rt_bot_internal *)intern.idb_ptr;

    RT_BOT_CK_MAGIC(bot);

    /* convert maximum error, edge length, and feature size to mm */
    if (args.max_chord_error > 0.0) {
	args.max_chord_error = args.max_chord_error * gedp->dbip->dbi_local2base;
    }

    if (args.min_edge_length > 0.0) {
	args.min_edge_length = args.min_edge_length * gedp->dbip->dbi_local2base;
    }

    if (args.feature_size >= 0.0) {
	/* use the new GCT decimator */
	const size_t orig_num_faces = bot->num_faces;
	size_t edges_removed;
	args.feature_size *= gedp->dbip->dbi_local2base;
	edges_removed = rt_bot_decimate_gct(bot, args.feature_size);
	bu_log("original face count = %zu\n", orig_num_faces);
	bu_log("\tedges removed = %zu\n", edges_removed);
	bu_log("\tnew face count = %zu\n", bot->num_faces);
    } else {
	/* use the old decimator */
	if (rt_bot_decimate(bot, args.max_chord_error, args.max_normal_error,
		args.min_edge_length) < 0) {
	    bu_vls_printf(gedp->ged_result_str, "Decimation Error\n");
	    rt_db_free_internal(&intern);
	    return BRLCAD_ERROR;
	}
    }

    /* save the result to the database */
    /* XXX - should this be rt_db_put_internal() instead? */
    if (wdb_put_internal(wdbp, argv[0], &intern, 1.0) < 0) {
	bu_vls_printf(gedp->ged_result_str,
		      "Failed to write decimated BOT back to database\n");
	return BRLCAD_ERROR;
    }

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
