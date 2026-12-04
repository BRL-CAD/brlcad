/*                           D B . C
 * BRL-CAD
 *
 * Copyright (c) 2008-2026 United States Government as represented by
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
/** @file libged/db.c
 *
 * Database-oriented commands and the common "db" command namespace.
 *
 * Applications may extend this namespace by registering a BU_CLBK_DURING
 * callback on "db".  The callback is invoked only when the requested
 * subcommand is not in the libged table below, and receives the complete
 * original argv (beginning with "db").
 */

#include "common.h"

#include <inttypes.h>
#include <string.h>

#include "bu/arg.h"
#include "bu/malloc.h"

#include "../ged_private.h"


struct _ged_db_info {
    struct ged *gedp;
    int help;
};

struct db_find_args {
    int all;
    int help;
};

static const struct bu_arg_option db_find_options[] = {
    BU_ARG_FLAG("a", NULL, struct db_find_args, all,
	"Include hidden combinations"),
    BU_ARG_FLAG("h", "help", struct db_find_args, help,
	"Print help"),
    BU_ARG_ALIAS("?", NULL, "help", 1),
    BU_ARG_OPTION_NULL
};
static const struct bu_arg_operand db_find_operands[] = {
    BU_ARG_OPERAND("object", BU_ARG_VALUE_DB_OBJECT, 1,
	BU_ARG_COUNT_UNLIMITED, "Objects to search for", "ged.db_object_any"),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_schema db_find_schema = {
    "find", "List combinations that reference specified objects",
    db_find_options, db_find_operands, BU_ARG_PARSE_OPTIONS_FIRST, BU_ARG_SCHEMA_CONSTRAINTS(NULL, NULL)
};
static const struct bu_arg_option db_find_dispatch_options[] = {
    BU_ARG_UNBOUND("a", NULL, "a", BU_ARG_VALUE_FLAG, BU_ARG_NONE, NULL, "Include hidden combinations", NULL),
    BU_ARG_UNBOUND("h", "help", "help", BU_ARG_VALUE_FLAG, BU_ARG_NONE, NULL, "Print help", NULL),
    BU_ARG_ALIAS("?", NULL, "help", 1),
    BU_ARG_OPTION_NULL
};
static const struct bu_arg_schema db_find_dispatch_schema =
    BU_ARG_SCHEMA_EXTERNAL("find", "List combinations that reference specified objects",
	db_find_dispatch_options, NULL, BU_ARG_PARSE_OPTIONS_FIRST,
	NULL, NULL, NULL);
GED_DEFINE_NO_ARG_SCHEMA_NAMED(db_version_schema, "version",
    "Report the open database format version", BU_ARG_PARSE_OPTIONS_FIRST);
static const struct bu_arg_option db_root_options[] = {
    BU_ARG_FLAG("h", "help", struct _ged_db_info, help, "Print help"),
    BU_ARG_ALIAS("?", NULL, "help", 1),
    BU_ARG_OPTION_NULL
};
static const struct bu_arg_schema db_root_schema = {
    "db", "Database commands", db_root_options, NULL,
    BU_ARG_PARSE_OPTIONS_FIRST, BU_ARG_SCHEMA_CONSTRAINTS(NULL, NULL)
};


static void
find_ref(struct db_i *dbip,
	 struct rt_comb_internal *comb,
	 union tree *comb_leaf,
	 void *object,
	 void *comb_name_ptr,
	 void *user_ptr3,
	 void *UNUSED(user_ptr4))
{
    char *obj_name;
    char *comb_name;
    struct ged *gedp = (struct ged *)user_ptr3;

    if (dbip) RT_CK_DBI(dbip);
    if (comb) RT_CK_COMB(comb);
    RT_CK_TREE(comb_leaf);

    obj_name = (char *)object;
    if (!BU_STR_EQUAL(comb_leaf->tr_l.tl_name, obj_name))
	return;

    comb_name = (char *)comb_name_ptr;
    bu_vls_printf(gedp->ged_result_str, "%s ", comb_name);
}


static int
_db_find_core(struct ged *gedp, int argc, const char *argv[])
{
    int k;
    struct directory *dp;
    struct rt_db_internal intern;
    struct rt_comb_internal *comb = (struct rt_comb_internal *)NULL;
    int operand_index;
    struct db_find_args args = {0, 0};

    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    bu_vls_trunc(gedp->ged_result_str, 0);

    if (argc == 1) {
	char *help = bu_arg_schema_help(&db_find_schema, argv[0]);
	if (help) {
	    bu_vls_strcat(gedp->ged_result_str, help);
	    bu_free(help, "db find help");
	}
	return GED_HELP;
    }

    operand_index = bu_arg_schema_parse_complete(&db_find_schema, &args,
	gedp->ged_result_str, argc - 1, argv + 1);
    if (operand_index < 0)
	return BRLCAD_ERROR;
    if (args.help) {
	char *help = bu_arg_schema_help(&db_find_schema, argv[0]);
	if (help)
	    bu_vls_strcat(gedp->ged_result_str, help);
	if (help)
	    bu_free(help, "db find help");
	return GED_HELP;
    }
    argc -= operand_index + 1;
    argv += operand_index + 1;

    FOR_ALL_DIRECTORY_START(dp, gedp->dbip)
	if (!(dp->d_flags & RT_DIR_COMB) ||
	    (!args.all && (dp->d_flags & RT_DIR_HIDDEN)))
	    continue;

	if (rt_db_get_internal(&intern, dp, gedp->dbip, (fastf_t *)NULL) < 0) {
	    bu_vls_printf(gedp->ged_result_str, "Database read error, aborting");
	    return BRLCAD_ERROR;
	}

	comb = (struct rt_comb_internal *)intern.idb_ptr;
	for (k = 1; k < argc; k++)
	    db_tree_funcleaf(gedp->dbip,
			     comb,
			     comb->tree,
			     find_ref,
			     (void *)argv[k],
			     (void *)dp->d_namep,
			     (void *)gedp,
			     (void *)NULL);

	rt_db_free_internal(&intern);
    FOR_ALL_DIRECTORY_END;

    return BRLCAD_OK;
}


int
ged_find_core(struct ged *gedp, int argc, const char *argv[])
{
    if (argc > 0 && argv && argv[0])
	bu_log("WARNING: top-level '%s' is deprecated and will be removed in a future release - use 'db find' instead.\n", argv[0]);

    return _db_find_core(gedp, argc, argv);
}


static int
_db_version_core(struct ged *gedp, int argc, const char *argv[])
{
    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    bu_vls_trunc(gedp->ged_result_str, 0);

    if (argc != 1) {
	char *help = bu_arg_schema_help(&db_version_schema, argv[0]);
	if (help) {
	    bu_vls_strcat(gedp->ged_result_str, help);
	    bu_free(help, "db version help");
	}
	return BRLCAD_ERROR;
    }

    bu_vls_printf(gedp->ged_result_str, "%d", db_version(gedp->dbip));
    return BRLCAD_OK;
}


int
ged_db_version_core(struct ged *gedp, int argc, const char *argv[])
{
    if (argc > 0 && argv && argv[0])
	bu_log("WARNING: top-level '%s' is deprecated and will be removed in a future release - use 'db version' instead.\n", argv[0]);

    return _db_version_core(gedp, argc, argv);
}


static int
_db_cmd_find(void *bs, int argc, const char **argv)
{
    struct _ged_db_info *gd = (struct _ged_db_info *)bs;


    if (argc == 2 && BU_STR_EQUAL(argv[1], HELPFLAG)) {
	char *help = bu_arg_schema_help(&db_find_schema, "db find");
	if (help) {
	    bu_vls_strcat(gd->gedp->ged_result_str, help);
	    bu_free(help, "db find help");
	}
	return BRLCAD_OK;
    }
    if (argc == 2 && BU_STR_EQUAL(argv[1], PURPOSEFLAG)) {
	bu_vls_printf(gd->gedp->ged_result_str, "%s\n", db_find_schema.help);
	return BRLCAD_OK;
    }

    if (argc == 1) {
	char *help = bu_arg_schema_help(&db_find_schema, "db find");
	if (help) {
	    bu_vls_strcat(gd->gedp->ged_result_str, help);
	    bu_free(help, "db find help");
	}
	return GED_HELP;
    }

    return _db_find_core(gd->gedp, argc, argv);
}


static int
_db_cmd_version(void *bs, int argc, const char **argv)
{
    struct _ged_db_info *gd = (struct _ged_db_info *)bs;


    if (argc == 2 && BU_STR_EQUAL(argv[1], HELPFLAG)) {
	char *help = bu_arg_schema_help(&db_version_schema, "db version");
	if (help) {
	    bu_vls_strcat(gd->gedp->ged_result_str, help);
	    bu_free(help, "db version help");
	}
	return BRLCAD_OK;
    }
    if (argc == 2 && BU_STR_EQUAL(argv[1], PURPOSEFLAG)) {
	bu_vls_printf(gd->gedp->ged_result_str, "%s\n", db_version_schema.help);
	return BRLCAD_OK;
    }

    if (argc != 1) {
	char *help = bu_arg_schema_help(&db_version_schema, "db version");
	if (help) {
	    bu_vls_strcat(gd->gedp->ged_result_str, help);
	    bu_free(help, "db version help");
	}
	return BRLCAD_ERROR;
    }

    return _db_version_core(gd->gedp, argc, argv);
}


static int
_db_cmd_forward(void *bs, const char *target, int argc, const char **argv)
{
    struct _ged_db_info *gd = (struct _ged_db_info *)bs;

    if (argc == 2 && BU_STR_EQUAL(argv[1], HELPFLAG)) {
	struct bu_vls invocation = BU_VLS_INIT_ZERO;
	char *help;
	bu_vls_printf(&invocation, "db %s", argv[0]);
	help = ged_cmd_help(target, bu_vls_cstr(&invocation));
	if (help) {
	    bu_vls_strcat(gd->gedp->ged_result_str, help);
	    bu_free(help, "forwarded database command help");
	}
	bu_vls_free(&invocation);
	return BRLCAD_OK;
    }
    if (argc == 2 && BU_STR_EQUAL(argv[1], PURPOSEFLAG)) {
	bu_vls_printf(gd->gedp->ged_result_str, "run the libged '%s' database command\n", target);
	return BRLCAD_OK;
    }

    const char **av = (const char **)bu_calloc((size_t)argc + 1, sizeof(const char *), "db subcommand argv");
    av[0] = target;
    for (int i = 1; i < argc; i++)
	av[i] = argv[i];

    int ret = ged_exec(gd->gedp, argc, av);
    bu_free((void *)av, "db subcommand argv");
    return ret;
}


/* Keep this an explicit database-command allowlist.  In particular, do not
 * turn "db" into a second spelling for every command in libged.  The generated
 * wrappers give each entry a distinct function pointer, allowing standard
 * subcommand help to report each command separately.
 */
#define DB_FORWARD_COMMANDS(X) \
    X(adjust, adjust) \
    X(arced, arced) \
    X(attr, attr) \
    X(bo, bo) \
    X(bot_face_sort, bot_face_sort) \
    X(bot_smooth, bot_smooth) \
    X(c, c) \
    X(cat, cat) \
    X(cc, cc) \
    X(close, closedb) \
    X(closedb, closedb) \
    X(color, color) \
    X(comb, comb) \
    X(comb_color, comb_color) \
    X(concat, concat) \
    X(copyeval, copyeval) \
    X(cp, cp) \
    X(dbip, dbip) \
    X(dump, dump) \
    X(dup, dup) \
    X(edcomb, edcomb) \
    X(edit, edit) \
    X(edmater, edmater) \
    X(expand, expand) \
    X(facetize, facetize) \
    X(form, form) \
    X(g, g) \
    X(get, get) \
    X(get_type, get_type) \
    X(hide, hide) \
    X(i, i) \
    X(importFg4Section, importFg4Section) \
    X(item, item) \
    X(keep, keep) \
    X(kill, kill) \
    X(killall, killall) \
    X(killtree, killtree) \
    X(l, l) \
    X(listeval, listeval) \
    X(log, log) \
    X(ls, ls) \
    X(lt, lt) \
    X(make, make) \
    X(make_name, make_name) \
    X(match, match) \
    X(mater, mater) \
    X(mirror, mirror) \
    X(move_arb_edge, move_arb_edge) \
    X(move_arb_face, move_arb_face) \
    X(mv, mv) \
    X(mvall, mvall) \
    X(nirt, nirt) \
    X(nmg_collapse, nmg_collapse) \
    X(ocenter, ocenter) \
    X(open, opendb) \
    X(opendb, opendb) \
    X(orotate, orotate) \
    X(oscale, oscale) \
    X(otranslate, otranslate) \
    X(pathlist, pathlist) \
    X(paths, paths) \
    X(prcolor, prcolor) \
    X(push, push) \
    X(put, put) \
    X(r, r) \
    X(rm, rm) \
    X(rmater, rmater) \
    X(rmap, rmap) \
    X(rotate_arb_face, rotate_arb_face) \
    X(shader, shader) \
    X(shells, shells) \
    X(showmats, showmats) \
    X(summary, summary) \
    X(title, title) \
    X(tol, tol) \
    X(tops, tops) \
    X(track, track) \
    X(unhide, unhide) \
    X(units, units) \
    X(whatid, whatid) \
    X(whichair, whichair) \
    X(whichid, whichid) \
    X(wmater, wmater) \
    X(xpush, xpush)

#define DB_DECLARE_FORWARD(_name, _target) \
    static int _db_cmd_ ## _name(void *bs, int argc, const char **argv) \
    { \
	return _db_cmd_forward(bs, #_target, argc, argv); \
    }

DB_FORWARD_COMMANDS(DB_DECLARE_FORWARD)

#define DB_DECLARE_SCHEMA(_name, _target) \
    static const struct bu_arg_schema db_ ## _name ## _schema = { \
	GED_STR(_name), "Forward a database command to libged", NULL, NULL, \
	BU_ARG_PARSE_OPTIONS_FIRST, BU_ARG_SCHEMA_CONSTRAINTS(NULL, NULL) \
    };
DB_FORWARD_COMMANDS(DB_DECLARE_SCHEMA)

static const struct bu_arg_option db_timestamp_options[] = {
    BU_ARG_UNBOUND(NULL, "tree", "tree", BU_ARG_VALUE_FLAG, BU_ARG_NONE,
	NULL, "Include the object hierarchy", NULL),
    BU_ARG_UNBOUND(NULL, "initialize", "initialize", BU_ARG_VALUE_FLAG,
	BU_ARG_NONE, NULL, "Enable timestamps and initialize missing values", NULL),
    BU_ARG_UNBOUND(NULL, "reset", "reset", BU_ARG_VALUE_FLAG, BU_ARG_NONE,
	NULL, "Reset all timestamps", NULL),
    BU_ARG_UNBOUND(NULL, "clear", "clear", BU_ARG_VALUE_FLAG, BU_ARG_NONE,
	NULL, "Disable and remove all timestamps", NULL),
    BU_ARG_OPTION_NULL
};
static const struct bu_arg_operand db_timestamp_operands[] = {
    BU_ARG_OPERAND("object", BU_ARG_VALUE_DB_OBJECT, 0, 1,
	"Object whose modification timestamp is reported", "ged.db_object_any"),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_schema db_timestamp_schema = {
    "timestamp", "Report or manage database object modification timestamps",
    db_timestamp_options, db_timestamp_operands, BU_ARG_PARSE_OPTIONS_FIRST,
    BU_ARG_SCHEMA_CONSTRAINTS(NULL, NULL)
};
static const struct bu_arg_operand db_touch_operands[] = {
    BU_ARG_OPERAND("object", BU_ARG_VALUE_DB_OBJECT, 1,
	BU_ARG_COUNT_UNLIMITED, "Objects to update", "ged.db_object_any"),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_schema db_touch_schema = {
    "touch", "Update modification timestamps on database objects", NULL,
    db_touch_operands, BU_ARG_PARSE_STOP_AT_FIRST_OPERAND,
    BU_ARG_SCHEMA_CONSTRAINTS(NULL, NULL)
};

static int _db_cmd_timestamp(void *, int, const char **);
static int _db_cmd_touch(void *, int, const char **);


#define DB_TREE_FORWARD(_name, _target) \
    BU_ARG_TREE_NODE(&db_ ## _name ## _schema, NULL, NULL, \
	BU_ARG_TREE_CHILD_AFTER_OPTIONS, _db_cmd_ ## _name),
static const struct bu_arg_tree_node db_subcommands[] = {
    DB_FORWARD_COMMANDS(DB_TREE_FORWARD)
    BU_ARG_TREE_NODE(&db_find_dispatch_schema, NULL, NULL,
	BU_ARG_TREE_CHILD_AFTER_OPTIONS, _db_cmd_find),
    BU_ARG_TREE_NODE(&db_timestamp_schema, NULL, NULL,
	BU_ARG_TREE_CHILD_AFTER_OPTIONS, _db_cmd_timestamp),
    BU_ARG_TREE_NODE(&db_touch_schema, NULL, NULL,
	BU_ARG_TREE_CHILD_AFTER_OPTIONS, _db_cmd_touch),
    BU_ARG_TREE_NODE(&db_version_schema, NULL, NULL,
	BU_ARG_TREE_CHILD_AFTER_OPTIONS, _db_cmd_version),
    BU_ARG_TREE_NODE_NULL
};
#undef DB_TREE_FORWARD
static const struct bu_arg_tree db_tree = {
    &db_root_schema, db_subcommands, BU_ARG_TREE_CHILD_AFTER_OPTIONS
};


static int
_db_cmd_schema_message(void *bs, int argc, const char **argv,
	const struct bu_arg_schema *schema)
{
    struct _ged_db_info *gd = (struct _ged_db_info *)bs;

    if (argc != 2)
	return 0;
    if (BU_STR_EQUAL(argv[1], HELPFLAG)) {
	if (schema == &db_timestamp_schema)
	    bu_vls_printf(gd->gedp->ged_result_str,
		"Usage: db timestamp [--tree] object\n"
		"       db timestamp --initialize\n"
		"       db timestamp --reset\n"
		"       db timestamp --clear\n%s\n", schema->help);
	else
	    bu_vls_printf(gd->gedp->ged_result_str,
		"Usage: db touch object [object ...]\n%s\n", schema->help);
	return 1;
    }
    if (BU_STR_EQUAL(argv[1], PURPOSEFLAG)) {
	bu_vls_printf(gd->gedp->ged_result_str, "%s\n", schema->help);
	return 1;
    }
    return 0;
}


static int
_db_cmd_timestamp(void *bs, int argc, const char **argv)
{
    struct _ged_db_info *gd = (struct _ged_db_info *)bs;
    struct directory *dp;
    int64_t timestamp;
    size_t changed = 0;
    int recursive = 0;
    int status;

    if (_db_cmd_schema_message(bs, argc, argv, &db_timestamp_schema))
	return BRLCAD_OK;
    GED_CHECK_DATABASE_OPEN(gd->gedp, BRLCAD_ERROR);

    if (argc == 2 && (BU_STR_EQUAL(argv[1], "--initialize") ||
	BU_STR_EQUAL(argv[1], "--reset") || BU_STR_EQUAL(argv[1], "--clear"))) {
	GED_CHECK_READ_ONLY(gd->gedp, BRLCAD_ERROR);
	if (BU_STR_EQUAL(argv[1], "--initialize"))
	    status = db_timestamp_initialize(gd->gedp->dbip, -1, &changed);
	else if (BU_STR_EQUAL(argv[1], "--reset"))
	    status = db_timestamp_reset(gd->gedp->dbip, -1, &changed);
	else
	    status = db_timestamp_clear(gd->gedp->dbip, &changed);
	if (status != DB_TIMESTAMP_OK) {
	    bu_vls_printf(gd->gedp->ged_result_str,
		"Unable to complete database timestamp operation %s", argv[1]);
	    return BRLCAD_ERROR;
	}
	bu_vls_printf(gd->gedp->ged_result_str, "%zu", changed);
	return BRLCAD_OK;
    }

    if (argc == 3 && BU_STR_EQUAL(argv[1], "--tree")) {
	recursive = 1;
	argv++;
	argc--;
    }
    if (argc != 2)
	return BRLCAD_ERROR;
    dp = db_lookup(gd->gedp->dbip, argv[1], LOOKUP_QUIET);
    if (dp == RT_DIR_NULL) {
	bu_vls_printf(gd->gedp->ged_result_str, "%s: object not found", argv[1]);
	return BRLCAD_ERROR;
    }
    status = db_timestamp(recursive ? NULL : &timestamp,
	recursive ? &timestamp : NULL, gd->gedp->dbip, dp);
    if (status == DB_TIMESTAMP_MISSING) {
	bu_vls_printf(gd->gedp->ged_result_str, "%s: mtime is not set", argv[1]);
	return BRLCAD_ERROR;
    }
    if (status == DB_TIMESTAMP_INVALID) {
	bu_vls_printf(gd->gedp->ged_result_str, "%s: mtime is invalid", argv[1]);
	return BRLCAD_ERROR;
    }
    if (status != DB_TIMESTAMP_OK) {
	bu_vls_printf(gd->gedp->ged_result_str, "%s: unable to determine mtime", argv[1]);
	return BRLCAD_ERROR;
    }
    bu_vls_printf(gd->gedp->ged_result_str, "%" PRId64, timestamp);
    return BRLCAD_OK;
}


static int
_db_cmd_touch(void *bs, int argc, const char **argv)
{
    struct _ged_db_info *gd = (struct _ged_db_info *)bs;

    if (_db_cmd_schema_message(bs, argc, argv, &db_touch_schema))
	return BRLCAD_OK;
    GED_CHECK_DATABASE_OPEN(gd->gedp, BRLCAD_ERROR);
    GED_CHECK_READ_ONLY(gd->gedp, BRLCAD_ERROR);
    if (argc < 2)
	return BRLCAD_ERROR;

    for (int i = 1; i < argc; i++) {
	struct directory *dp = db_lookup(gd->gedp->dbip, argv[i], LOOKUP_QUIET);
	if (dp == RT_DIR_NULL) {
	    bu_vls_printf(gd->gedp->ged_result_str, "%s: object not found", argv[i]);
	    return BRLCAD_ERROR;
	}
	int status = db_timestamp_touch(gd->gedp->dbip, dp);
	if (status == DB_TIMESTAMP_DISABLED) {
	    bu_vls_printf(gd->gedp->ged_result_str,
		"Database timestamps are disabled; run db timestamp --initialize");
	    return BRLCAD_ERROR;
	}
	if (status != DB_TIMESTAMP_OK) {
	    bu_vls_printf(gd->gedp->ged_result_str,
		"%s: unable to update mtime", argv[i]);
	    return BRLCAD_ERROR;
	}
    }
    return BRLCAD_OK;
}


int
ged_db_core(struct ged *gedp, int argc, const char *argv[])
{
    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    const int original_argc = argc;
    const char **original_argv = argv;
    struct _ged_db_info gd;
    gd.gedp = gedp;
    gd.help = 0;

    bu_vls_trunc(gedp->ged_result_str, 0);

    argc--;
    argv++;

    const char *help_target = NULL;
    if (argc > 1 && (BU_STR_EQUAL(argv[0], "help") ||
	    BU_STR_EQUAL(argv[0], "-h") || BU_STR_EQUAL(argv[0], "--help") ||
	    BU_STR_EQUAL(argv[0], "?")))
	help_target = argv[1];

    if (help_target) {
	const struct bu_arg_tree_node *node = bu_arg_tree_find_subcommand(&db_tree,
		help_target);
	if (node && node->execute) {
	    const char *help_argv[] = {node->schema->name, HELPFLAG};
	    (void)node->execute((void *)&gd, 2, help_argv);
	    return GED_HELP;
	}
    }

    if (!argc || BU_STR_EQUAL(argv[0], "help")) {
	char *help = bu_arg_tree_help(&db_tree, "db");
	if (help) {
	    bu_vls_strcat(gedp->ged_result_str, help);
	    bu_free(help, "db tree help");
	}
	return GED_HELP;
    }

    if (BU_STR_EQUAL(argv[0], "-h") || BU_STR_EQUAL(argv[0], "--help") ||
	BU_STR_EQUAL(argv[0], "?")) {
	char *help = bu_arg_tree_help(&db_tree, "db");
	if (help) {
	    bu_vls_strcat(gedp->ged_result_str, help);
	    bu_free(help, "db tree help");
	}
	return GED_HELP;
    }

    int ret = BRLCAD_ERROR;
    if (bu_arg_tree_dispatch(&db_tree, (void *)&gd, argc, argv, &ret) == 0)
	return ret;

    if (gd.help) {
	char *root_help = bu_arg_tree_help(&db_tree, "db");
	if (root_help) {
	    bu_vls_strcat(gedp->ged_result_str, root_help);
	    bu_free(root_help, "db tree help");
	}
	return GED_HELP;
    }

    bu_clbk_t clbk = NULL;
    void *clbk_data = NULL;
    if (ged_clbk_get(&clbk, &clbk_data, gedp, "db", BU_CLBK_DURING) == BRLCAD_OK && clbk)
	return ged_clbk_exec(gedp->ged_result_str, gedp, GED_CMD_RECURSION_LIMIT, clbk, original_argc, original_argv, (void *)gedp, clbk_data);

    bu_vls_printf(gedp->ged_result_str, "db: unknown subcommand '%s'\n", argv[0]);
    char *help = bu_arg_tree_help(&db_tree, "db");
    if (help) {
	bu_vls_strcat(gedp->ged_result_str, help);
	bu_free(help, "db tree help");
    }
    return BRLCAD_ERROR | GED_UNKNOWN;
}


#include "../include/plugin.h"

#define GED_DB_COMMANDS(X, XID) \
    X(db, ged_db_core, GED_CMD_DEFAULT, &db_root_schema) \
    X(dbfind, ged_find_core, GED_CMD_DEFAULT, &db_find_schema) \
    X(dbversion, ged_db_version_core, GED_CMD_DEFAULT, &db_version_schema) \
    X(find, ged_find_core, GED_CMD_DEFAULT, &db_find_schema) \
    X(version, ged_db_version_core, GED_CMD_DEFAULT, &db_version_schema) \

GED_DECLARE_COMMAND_SET_WITH_NATIVE_SCHEMA(GED_DB_COMMANDS)
GED_DECLARE_PLUGIN_MANIFEST_WITH_NATIVE_SCHEMA("libged_db", 1, GED_DB_COMMANDS)

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
