/*                   B O T _ F A C E _ S O R T . C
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
/** @file libged/bot_face_sort.c
 *
 * The bot_face_sort command.
 *
 */

#include "common.h"

#include <stdlib.h>
#include <ctype.h>
#include <string.h>

#include "bu/arg.h"
#include "rt/geom.h"
#include "ged.h"

struct bot_face_sort_args {
    int print_help;
};

static const struct bu_arg_option bot_face_sort_options[] = {
    BU_ARG_FLAG("h", "help", struct bot_face_sort_args, print_help,
	"Print command help"),
    BU_ARG_OPTION_NULL
};
static const struct bu_arg_operand bot_face_sort_operands[] = {
    BU_ARG_OPERAND_VALIDATE("triangles_per_piece", BU_ARG_VALUE_INTEGER, 1, 1,
	bu_arg_positive_integer_validate, "Positive triangle count per piece", NULL),
    BU_ARG_OPERAND("bot", BU_ARG_VALUE_DB_OBJECT, 1, BU_ARG_COUNT_UNLIMITED,
	"BoT object to sort", "ged.db_object"),
    BU_ARG_OPERAND_NULL
};
const struct bu_arg_schema ged_bot_face_sort_schema = BU_ARG_SCHEMA(
    "bot_face_sort", "Sort BoT faces into pieces", bot_face_sort_options,
    bot_face_sort_operands, BU_ARG_PARSE_INTERSPERSED,
    BU_ARG_SCHEMA_META_HELP(NULL, NULL, NULL, NULL, NULL));

static void
bot_face_sort_usage(struct bu_vls *result, const char *cmd)
{
    char *help = bu_arg_schema_help(&ged_bot_face_sort_schema, cmd);

    if (help) {
	bu_vls_sprintf(result, "%s", help);
	bu_free(help, "command schema help");
    }
}


int
ged_bot_face_sort_core(struct ged *gedp, int argc, const char *argv[])
{
    int i;
    int tris_per_piece=0;
    struct bot_face_sort_args args = {0};
    const char *cmd;
    int operand_index;

    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    /* initialize result */
    bu_vls_trunc(gedp->ged_result_str, 0);

    cmd = argv[0];
    argc--; argv++;
    if (!argc) {
	bot_face_sort_usage(gedp->ged_result_str, cmd);
	return GED_HELP;
    }

    operand_index = bu_arg_schema_parse_complete(&ged_bot_face_sort_schema,
	&args, gedp->ged_result_str, argc, argv);
    if (operand_index < 0) {
	bot_face_sort_usage(gedp->ged_result_str, cmd);
	return BRLCAD_ERROR;
    }
    if (args.print_help) {
	bot_face_sort_usage(gedp->ged_result_str, cmd);
	return GED_HELP;
    }
    argc -= operand_index;
    argv += operand_index;

    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_READ_ONLY(gedp, BRLCAD_ERROR);

    bu_arg_integer_from_str(NULL, &tris_per_piece, argv[0], 0);

    for (i = 1; i < argc; i++) {
	struct directory *dp;
	struct rt_db_internal intern;
	struct rt_bot_internal *bot;

	dp = db_lookup(gedp->dbip, argv[i], LOOKUP_NOISY);
	if (dp == RT_DIR_NULL) {
	    continue;
	}

	GED_DB_GET_INTERN(gedp, &intern, dp, bn_mat_identity, BRLCAD_ERROR);

	if (intern.idb_major_type != DB5_MAJORTYPE_BRLCAD || intern.idb_minor_type != DB5_MINORTYPE_BRLCAD_BOT) {
	    rt_db_free_internal(&intern);
	    bu_vls_printf(gedp->ged_result_str,
			  "%s is not a BOT primitive, skipped\n",
			  dp->d_namep);
	    continue;
	}

	bot = (struct rt_bot_internal *)intern.idb_ptr;
	RT_BOT_CK_MAGIC(bot);

	bu_log("processing %s (%zu triangles)\n", dp->d_namep, bot->num_faces);

	if (rt_bot_sort_faces(bot, tris_per_piece)) {
	    rt_db_free_internal(&intern);
	    bu_vls_printf(gedp->ged_result_str,
			  "Face sort failed for %s, this BOT not sorted\n",
			  dp->d_namep);
	    continue;
	}

	GED_DB_PUT_INTERN(gedp, dp, &intern, BRLCAD_ERROR);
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
