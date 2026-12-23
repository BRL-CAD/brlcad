/*                         P U T . C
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
/** @file libged/put.c
 *
 * The put command.
 *
 */

#include "common.h"

#include <stdlib.h>
#include <ctype.h>
#include <string.h>

#include "../ged_private.h"
#include "bu/arg.h"
#include "ged.h"

static const struct bu_arg_schema *put_schema(void);

struct put_args {
    int force;
};

static const struct rt_functab *
put_functab_by_label(const char *label, char normalized[16])
{
    size_t i;

    if (!label || !normalized)
	return NULL;
    for (i = 0; label[i] && i < 15; i++)
	normalized[i] = isupper((unsigned char)label[i]) ?
	    (char)tolower((unsigned char)label[i]) : label[i];
    normalized[i] = '\0';
    return rt_get_functab_by_label(normalized);
}


int
ged_put_core(struct ged *gedp, int argc, const char *argv[])
{
    struct rt_db_internal intern;
    const struct rt_functab *ftp;
    struct put_args args = {0};
    int object_arg;
    int type_arg;
    char *name;
    char type[16];
    int operand_index;

    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_READ_ONLY(gedp, BRLCAD_ERROR);
    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    /* initialize result */
    bu_vls_trunc(gedp->ged_result_str, 0);

    /* must be wanting help */
    if (argc == 1) {
	ged_cmd_help_append(gedp->ged_result_str, argv[0], argv[0]);
	return GED_HELP;
    }

    operand_index = bu_arg_schema_parse_complete(put_schema(),
	&args, gedp->ged_result_str, argc - 1, argv + 1);
    if (operand_index < 0) {
	ged_cmd_help_append(gedp->ged_result_str, argv[0], argv[0]);
	return BRLCAD_ERROR;
    }

    object_arg = operand_index + 1;
    type_arg = object_arg + 1;

    name = (char *)argv[object_arg];

    if (db_lookup(gedp->dbip, name, LOOKUP_QUIET) != RT_DIR_NULL) {
	bu_vls_printf(gedp->ged_result_str, "%s already exists", name);
	return BRLCAD_ERROR;
    }

    RT_DB_INTERNAL_INIT(&intern);

    ftp = put_functab_by_label(argv[type_arg], type);
    if (ftp == NULL) {
	bu_vls_printf(gedp->ged_result_str, "%s is an unknown object type.", type);
	return BRLCAD_ERROR;
    }

    RT_CK_FUNCTAB(ftp);

    if (ftp->ft_make) {
	point_t origin = {0.0, 0.0, 0.0};
	ftp->ft_make(ftp, &intern, NULL, origin, 1.0);
    } else {
	rt_generic_make(ftp, &intern);
    }

    if (!ftp->ft_adjust || ftp->ft_adjust(gedp->ged_result_str, &intern,
		argc - type_arg - 1, argv + type_arg + 1) & BRLCAD_ERROR) {
	rt_db_free_internal(&intern);
	return BRLCAD_ERROR;
    }

    if (!args.force && intern.idb_type == ID_ARB8) {
	struct rt_arb_internal suggestion;
	struct rt_wdb *wdbp = wdb_dbopen(gedp->dbip, RT_WDB_TYPE_DB_DEFAULT);
	int expected_type = 0;
	int suggestion_type = 0;
	int uvec[8], svec[11];
	(void)rt_arb_get_cgtype(&expected_type,
		(struct rt_arb_internal *)intern.idb_ptr,
		&wdbp->wdb_tol, uvec, svec);
	if (_ged_validate_arb(gedp, &intern, "object was not created", expected_type,
			      &suggestion, &suggestion_type) != BRLCAD_OK) {
	    if (suggestion_type)
		_ged_append_arb_put_suggestion(gedp, "put", name, &suggestion);
	    rt_db_free_internal(&intern);
	    return BRLCAD_ERROR;
	}
    }

    struct rt_wdb *wdbp = wdb_dbopen(gedp->dbip, RT_WDB_TYPE_DB_DEFAULT);
    if (wdb_put_internal(wdbp, name, &intern, 1.0) < 0) {
	bu_vls_printf(gedp->ged_result_str, "wdb_put_internal(%s)", name);
	return BRLCAD_ERROR;
    }

    return BRLCAD_OK;
}

#include "../include/plugin.h"

static int
put_primitive_type_validate(struct bu_vls *msg, const char *arg)
{
    char type[16];

    if (put_functab_by_label(arg, type))
	return 0;
    if (msg)
	bu_vls_printf(msg, "%s is an unknown primitive type", type);
    return -1;
}

static int
put_schema_validate(const struct bu_arg_schema *schema, size_t argc,
	const char **argv, size_t cursor_arg, struct bu_arg_validate_result *result)
{
    struct bu_arg_schema flat = *schema;
    int ret;

    ret = bu_arg_schema_validate_syntax(&flat, argc, argv, cursor_arg, result);
    if (ret || result->state == BU_ARG_VALIDATE_INVALID || argc < 2)
	return ret;

    size_t type_index = (BU_STR_EQUAL(argv[0], "-f") ||
	BU_STR_EQUAL(argv[0], "--force")) ? 2 : 1;
    if (argc <= type_index)
	return ret;

    /* While editing the primitive-type token, retain the semantic provider's
     * prefix completion.  The complete execution parse and every subsequent
     * operand position require a real librt primitive label. */
    if (cursor_arg == type_index && cursor_arg < argc)
	return 0;
    if (put_primitive_type_validate(NULL, argv[type_index]) == 0)
	return 0;

    bu_arg_validate_result_clear(result);
    result->state = BU_ARG_VALIDATE_INVALID;
    result->token_start = type_index;
    result->token_end = type_index;
    result->expected = BU_ARG_EXPECT_OPERAND;
    result->completion_type = BU_ARG_VALUE_KEYWORD;
    result->hint = "unknown primitive type";
    result->semantic_provider = "ged.primitive_type";
    return 0;
}

static const struct bu_arg_operand put_schema_operands[] = {
    BU_ARG_OPERAND("object", BU_ARG_VALUE_STRING, 1, 1, "New object name", NULL),
    BU_ARG_OPERAND("primitive_type", BU_ARG_VALUE_STRING, 1, 1,
	"Primitive type", "ged.primitive_type"),
    BU_ARG_OPERAND("attributes", BU_ARG_VALUE_RAW, 0, BU_ARG_COUNT_UNLIMITED,
	"Primitive-specific attribute/value arguments", NULL),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_option put_schema_options[] = {
    BU_ARG_FLAG("f", "force", struct put_args, force,
	"Create ARBs without geometry validation"),
    BU_ARG_OPTION_NULL
};
static const struct bu_arg_schema put_cmd_schema = {
    "put", "Create a database primitive", put_schema_options,
    put_schema_operands, BU_ARG_PARSE_OPTIONS_FIRST,
    BU_ARG_SCHEMA_CONSTRAINTS(put_schema_validate, NULL)
};

static const struct bu_arg_schema *
put_schema(void)
{
    return &put_cmd_schema;
}

#define GED_PUT_COMMANDS(X, XID) \
    X(put, ged_put_core, GED_CMD_DEFAULT, &put_cmd_schema) \

GED_DECLARE_COMMAND_SET_WITH_NATIVE_SCHEMA(GED_PUT_COMMANDS)
GED_DECLARE_PLUGIN_MANIFEST_WITH_NATIVE_SCHEMA("libged_put", 1, GED_PUT_COMMANDS)

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
