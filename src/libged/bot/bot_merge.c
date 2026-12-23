/*                         B O T _ M E R G E . C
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
/** @file libged/bot_merge.c
 *
 * The bot_merge command.
 *
 */

#include "common.h"

#include <stdlib.h>
#include <ctype.h>
#include <string.h>

#include "bu/arg.h"
#include "rt/geom.h"

#include "../ged_private.h"


struct bot_merge_args {
    int print_help;
};

static const struct bu_arg_option bot_merge_options[] = {
    BU_ARG_FLAG("h", "help", struct bot_merge_args, print_help,
	"Print command help"),
    BU_ARG_OPTION_NULL
};
static const struct bu_arg_operand bot_merge_operands[] = {
    BU_ARG_OPERAND("destination", BU_ARG_VALUE_STRING, 1, 1,
	"Name for the merged BoT", NULL),
    BU_ARG_OPERAND("source", BU_ARG_VALUE_DB_OBJECT, 1, BU_ARG_COUNT_UNLIMITED,
	"Source BoT object", "ged.db_object"),
    BU_ARG_OPERAND_NULL
};
const struct bu_arg_schema ged_bot_merge_schema = BU_ARG_SCHEMA(
    "bot_merge", "Merge BoT objects", bot_merge_options,
    bot_merge_operands, BU_ARG_PARSE_INTERSPERSED,
    BU_ARG_SCHEMA_META_HELP(NULL, NULL, NULL, NULL, NULL));

static void
bot_merge_usage(struct bu_vls *result, const char *cmd)
{
    char *help = bu_arg_schema_help(&ged_bot_merge_schema, cmd);

    if (help) {
	bu_vls_sprintf(result, "%s", help);
	bu_free(help, "command schema help");
    }
}


int
ged_bot_merge_core(struct ged *gedp, int argc, const char *argv[])
{
    struct directory *dp, *new_dp;
    struct rt_db_internal intern;
    struct rt_bot_internal **bots;
    struct bu_attribute_value_set attributes;
    int i, idx;
    struct bot_merge_args args = {0};
    const char *cmd;
    int operand_index;

    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    /* initialize result */
    bu_vls_trunc(gedp->ged_result_str, 0);

    cmd = argv[0];
    argc--; argv++;
    if (!argc) {
	bot_merge_usage(gedp->ged_result_str, cmd);
	return GED_HELP;
    }

    operand_index = bu_arg_schema_parse_complete(&ged_bot_merge_schema, &args,
	gedp->ged_result_str, argc, argv);
    if (operand_index < 0) {
	bot_merge_usage(gedp->ged_result_str, cmd);
	return BRLCAD_ERROR;
    }
    if (args.print_help) {
	bot_merge_usage(gedp->ged_result_str, cmd);
	return GED_HELP;
    }
    argc -= operand_index;
    argv += operand_index;

    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_READ_ONLY(gedp, BRLCAD_ERROR);
    GED_CHECK_EXISTS(gedp, argv[0], LOOKUP_QUIET, BRLCAD_ERROR);
    bu_avs_init_empty(&attributes);
    bots = (struct rt_bot_internal **)bu_calloc(argc - 1, sizeof(struct rt_bot_internal *), "bot internal");

    /* read in all the bots */
    for (idx = 0, i = 1; i < argc; ++i) {
	if ((dp = db_lookup(gedp->dbip, argv[i], LOOKUP_NOISY)) == RT_DIR_NULL) {
	    continue;
	}

	GED_DB_GET_INTERN(gedp, &intern, dp, bn_mat_identity, BRLCAD_ERROR);

	if (intern.idb_major_type != DB5_MAJORTYPE_BRLCAD || intern.idb_minor_type != DB5_MINORTYPE_BRLCAD_BOT) {
	    bu_vls_printf(gedp->ged_result_str, "%s: %s is not a BOT solid!  Skipping.\n", cmd, argv[i]);
	    rt_db_free_internal(&intern);
	    continue;
	}

	bots[idx] = (struct rt_bot_internal *)intern.idb_ptr;
	if (!idx)
	    bu_avs_merge(&attributes, &intern.idb_avs);

	intern.idb_ptr = (void *)0;
	rt_db_free_internal(&intern);

	RT_BOT_CK_MAGIC(bots[idx]);
	idx++;
    }

    if (idx == 0) {
	bu_vls_printf(gedp->ged_result_str, "%s: No BOT solids given.\n", cmd);
	bu_avs_free(&attributes);
	bu_free(bots, "bots");
	return BRLCAD_ERROR;
    }

    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_type = ID_BOT;
    intern.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern.idb_minor_type = DB5_MINORTYPE_BRLCAD_BOT;
    intern.idb_meth = &OBJ[ID_BOT];
    intern.idb_ptr = rt_bot_merge(idx, (const struct rt_bot_internal * const *)(bots));

    if (!intern.idb_ptr) {
	bu_vls_printf(gedp->ged_result_str,
		"%s: input BoTs are incompatible or too large to merge\n", cmd);
	for (i = 0; i < idx; ++i) {
	    struct rt_db_internal input_internal;
	    RT_DB_INTERNAL_INIT(&input_internal);
	    input_internal.idb_major_type = DB5_MAJORTYPE_BRLCAD;
	    input_internal.idb_minor_type = ID_BOT;
	    input_internal.idb_meth = &OBJ[ID_BOT];
	    input_internal.idb_ptr = bots[i];
	    rt_db_free_internal(&input_internal);
	}
	bu_avs_free(&attributes);
	bu_free(bots, "bots");
	return BRLCAD_ERROR;
    }
    bu_avs_merge(&intern.idb_avs, &attributes);
    bu_avs_free(&attributes);

    GED_DB_DIRADD(gedp, new_dp, argv[0], RT_DIR_PHONY_ADDR, 0, RT_DIR_SOLID, (void *)&intern.idb_type, BRLCAD_ERROR);
    GED_DB_PUT_INTERN(gedp, new_dp, &intern, BRLCAD_ERROR);

    for (i = 0; i < idx; ++i) {
	/* fill in an rt_db_internal so we can free it */
	struct rt_db_internal internal;
	RT_DB_INTERNAL_INIT(&internal);
	internal.idb_major_type = DB5_MAJORTYPE_BRLCAD;
	internal.idb_minor_type = ID_BOT;
	internal.idb_meth = &OBJ[ID_BOT];
	internal.idb_ptr = bots[i];

	rt_db_free_internal(&internal);
    }

    bu_free(bots, "bots");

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
