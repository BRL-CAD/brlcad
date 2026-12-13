/*                   T E S T _ A R B _ C R E A T E . C
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */

#include "common.h"

#include <stdio.h>
#include <string.h>

#include "bu.h"
#include "ged.h"
#include "raytrace.h"
#include "wdb.h"


static int
run(struct ged *gedp, const char **argv)
{
    int argc = 0;
    while (argv[argc])
	argc++;
    return ged_exec(gedp, argc, argv);
}


static int
snapshot(struct ged *gedp, const char *name, struct bu_vls *result)
{
    struct directory *dp = db_lookup(gedp->dbip, name, LOOKUP_QUIET);
    struct rt_db_internal intern;
    int ret;

    if (dp == RT_DIR_NULL || rt_db_get_internal(&intern, dp, gedp->dbip, NULL) < 0)
	return BRLCAD_ERROR;
    ret = intern.idb_meth->ft_get(result, &intern, NULL);
    rt_db_free_internal(&intern);
    return ret;
}


static int
object_exists(struct ged *gedp, const char *name)
{
    return db_lookup(gedp->dbip, name, LOOKUP_QUIET) == RT_DIR_NULL ? 0 : 1;
}


static int
run_suggestion(struct ged *gedp, const char *prefix)
{
    const char *suggestion = strstr(bu_vls_cstr(gedp->ged_result_str), prefix);
    char command[2048];
    const char **suggested_argv = NULL;
    int suggested_argc;
    int result;

    if (!suggestion)
	return BRLCAD_ERROR;
    bu_strlcpy(command, suggestion + 1, sizeof(command));
    command[strcspn(command, "\n")] = '\0';
    if (bu_argv_from_tcl_list(command, &suggested_argc, &suggested_argv) != 0)
	return BRLCAD_ERROR;
    result = ged_exec(gedp, suggested_argc, suggested_argv);
    bu_free((void *)suggested_argv, "suggested command arguments");
    if (result != BRLCAD_OK)
	bu_log("FAIL: suggested command failed: %s\n", command);
    return result;
}


int
main(int argc, char **argv)
{
    const char *wrong_order[] = {
	"in", "reordered.s", "arb8",
	"0", "0", "0", "1", "0", "0", "1", "1", "0", "0", "1", "0",
	"0", "0", "1", "1", "1", "1", "1", "0", "1", "0", "1", "1", NULL
    };
    const char *bad_number[] = {
	"in", "bad_number.s", "arb4", "0", "0", "0", "1", "0", "0",
	"0", "1", "0", "0", "0", "bad", NULL
    };
    const char *extra_coordinate[] = {
	"in", "extra_coordinate.s", "arb4", "0", "0", "0", "1", "0", "0",
	"0", "1", "0", "0", "0", "1", "2", NULL
    };
    const char *wrong_order_put[] = {
	"put", "put_reordered.s", "arb8",
	"V1", "{0 0 0}", "V2", "{1 0 0}", "V3", "{1 1 0}", "V4", "{0 1 0}",
	"V5", "{0 0 1}", "V6", "{1 1 1}", "V7", "{1 0 1}", "V8", "{0 1 1}", NULL
    };
    const char *concave_put[] = {
	"put", "concave.s", "arb8",
	"V1", "{0 0 0}", "V2", "{1 0 0}", "V3", "{1 1 0}", "V4", "{0.6 0.4 0}",
	"V5", "{0 0 1}", "V6", "{1 0 1}", "V7", "{1 1 1}", "V8", "{0.6 0.4 1}", NULL
    };
    const char *forced_concave_put[] = {
	"put", "-f", "forced_concave.s", "arb8",
	"V1", "{0 0 0}", "V2", "{1 0 0}", "V3", "{1 1 0}", "V4", "{0.6 0.4 0}",
	"V5", "{0 0 1}", "V6", "{1 0 1}", "V7", "{1 1 1}", "V8", "{0.6 0.4 1}", NULL
    };
    const char *standard_in[] = {
	"in", "adjustable.s", "arb8",
	"0", "0", "0", "1", "0", "0", "1", "1", "0", "0", "1", "0",
	"0", "0", "1", "1", "0", "1", "1", "1", "1", "0", "1", "1", NULL
    };
    const char *make[] = {"make", "editable.s", "arb8", NULL};
    const char *bad_arb[] = {"arb", "create", "bad_arb.s", "nan", "0", NULL};
    const char *bad_adjust[] = {
	"adjust", "editable.s", "V4", "0.1 0 0", "V8", "0.1 0 1", NULL
    };
    const char *wrong_order_adjust[] = {
	"adjust", "adjustable.s", "V6", "1 1 1", "V7", "1 0 1", NULL
    };
    const char *bad_inside[] = {
	"inside", "editable.s", "bad_inside.s", "nan", "1", "1", "1", "1", "1", NULL
    };
    const char *bad_3pt[] = {
	"3ptarb", "bad_3pt.s", "x", "0", "0", "1", "0", "0", "1", "1", "0", "z", "0", "1", "1", NULL
    };
    const char *bad_mk3pt[] = {
	"arb", "mk3pt", "bad_mk3pt.s", "x", "0", "0", "1", "0", "0", "1", "1", "0", "z", "0", "1", "1", NULL
    };
    const char *bad_rfarb[] = {
	"rfarb", "bad_rfarb.s", "0", "0", "0", "0", "90",
	"x", "bad", "0", "y", "0", "0", "z", "0", "0", "1", NULL
    };
    const char *bad_mkrotf[] = {
	"arb", "mkrotf", "bad_mkrotf.s", "0", "0", "0", "0", "90",
	"x", "bad", "0", "y", "0", "0", "z", "0", "0", "1", NULL
    };
    const char *valid_3pt[] = {
	"3ptarb", "alias_3pt.s", "0", "0", "0", "1", "0", "0", "1", "1", "0", "z", "0", "1", "1", NULL
    };
    const char *valid_mk3pt[] = {
	"arb", "mk3pt", "subcmd_3pt.s", "0", "0", "0", "1", "0", "0", "1", "1", "0", "z", "0", "1", "1", NULL
    };
    const char *valid_rfarb[] = {
	"rfarb", "alias_rotf.s", "0", "0", "0", "45", "35",
	"z", "1", "0", "z", "1", "1", "z", "0", "1", "1", NULL
    };
    const char *valid_mkrotf[] = {
	"arb", "mkrotf", "subcmd_rotf.s", "0", "0", "0", "45", "35",
	"z", "1", "0", "z", "1", "1", "z", "0", "1", "1", NULL
    };
    char database_path[MAXPATHLEN] = {0};
    struct bu_vls before = BU_VLS_INIT_ZERO;
    struct bu_vls after = BU_VLS_INIT_ZERO;
    struct rt_wdb *wdbp;
    struct ged *gedp;
    FILE *fp;
    int failures = 0;

    bu_setprogname(argv[0]);
    if (argc != 1)
	return 1;

    fp = bu_temp_file(database_path, MAXPATHLEN);
    if (!fp)
	return 1;
    fclose(fp);
    wdbp = wdb_fopen(database_path);
    if (!wdbp || mk_id(wdbp, "ARB creation validation test") < 0)
	return 1;
    db_close(wdbp->dbip);
    gedp = ged_open("db", database_path, 1);
    if (!gedp)
	return 1;

    if (run(gedp, wrong_order) != BRLCAD_ERROR ||
	!strstr(bu_vls_cstr(gedp->ged_result_str), "Suggested reordered command:") ||
	object_exists(gedp, "reordered.s")) {
	bu_log("FAIL: wrong-order in command was not rejected with a suggestion: %s\n",
	       bu_vls_cstr(gedp->ged_result_str));
	failures++;
    } else {
	if (run_suggestion(gedp, "\nin ") != BRLCAD_OK) {
	    bu_log("FAIL: suggested in command failed: %s\n", bu_vls_cstr(gedp->ged_result_str));
	    failures++;
	}
    }

    if (run(gedp, bad_number) != BRLCAD_ERROR ||
	!strstr(bu_vls_cstr(gedp->ged_result_str), "Invalid ARB vertex 4 coordinate 3: bad") ||
	object_exists(gedp, "bad_number.s")) {
	bu_log("FAIL: invalid ARB coordinate handling: %s\n", bu_vls_cstr(gedp->ged_result_str));
	failures++;
    }
    if (run(gedp, extra_coordinate) != BRLCAD_ERROR || object_exists(gedp, "extra_coordinate.s")) {
	bu_log("FAIL: extra in coordinate was accepted: %s\n", bu_vls_cstr(gedp->ged_result_str));
	failures++;
    }
    if (run(gedp, wrong_order_put) != BRLCAD_ERROR || object_exists(gedp, "put_reordered.s") ||
	run_suggestion(gedp, "\nput ") != BRLCAD_OK) {
	bu_log("FAIL: wrong-order put handling failed: %s\n", bu_vls_cstr(gedp->ged_result_str));
	failures++;
    }
    if (run(gedp, concave_put) != BRLCAD_ERROR || object_exists(gedp, "concave.s")) {
	bu_log("FAIL: concave put was accepted: %s\n", bu_vls_cstr(gedp->ged_result_str));
	failures++;
    }
    {
	int force_ret = run(gedp, forced_concave_put);
	int force_exists = object_exists(gedp, "forced_concave.s");
	if (force_ret != BRLCAD_OK || !force_exists) {
	    bu_log("FAIL: forced put did not preserve invalid legacy geometry "
		   "(return %d, exists %d): %s\n", force_ret, force_exists,
		   bu_vls_cstr(gedp->ged_result_str));
	    failures++;
	}
    }
    if (run(gedp, bad_3pt) != BRLCAD_ERROR || object_exists(gedp, "bad_3pt.s")) {
	bu_log("FAIL: invalid 3ptarb was accepted: %s\n", bu_vls_cstr(gedp->ged_result_str));
	failures++;
    }
    if (run(gedp, bad_mk3pt) != BRLCAD_ERROR || object_exists(gedp, "bad_mk3pt.s")) {
	bu_log("FAIL: invalid arb mk3pt was accepted: %s\n", bu_vls_cstr(gedp->ged_result_str));
	failures++;
    }
    if (run(gedp, bad_rfarb) != BRLCAD_ERROR || object_exists(gedp, "bad_rfarb.s")) {
	bu_log("FAIL: invalid rfarb was accepted: %s\n", bu_vls_cstr(gedp->ged_result_str));
	failures++;
    }
    if (run(gedp, bad_mkrotf) != BRLCAD_ERROR || object_exists(gedp, "bad_mkrotf.s")) {
	bu_log("FAIL: invalid arb mkrotf was accepted: %s\n", bu_vls_cstr(gedp->ged_result_str));
	failures++;
    }
    if (run(gedp, bad_arb) != BRLCAD_ERROR || object_exists(gedp, "bad_arb.s")) {
	bu_log("FAIL: invalid arb create was accepted: %s\n", bu_vls_cstr(gedp->ged_result_str));
	failures++;
    }

    if (run(gedp, valid_3pt) != BRLCAD_OK ||
	snapshot(gedp, "alias_3pt.s", &before) != BRLCAD_OK ||
	run(gedp, valid_mk3pt) != BRLCAD_OK ||
	snapshot(gedp, "subcmd_3pt.s", &after) != BRLCAD_OK ||
	!BU_STR_EQUAL(bu_vls_cstr(&before), bu_vls_cstr(&after))) {
	bu_log("FAIL: arb mk3pt did not match 3ptarb: %s\n", bu_vls_cstr(gedp->ged_result_str));
	failures++;
    }

    bu_vls_trunc(&before, 0);
    bu_vls_trunc(&after, 0);
    if (run(gedp, valid_rfarb) != BRLCAD_OK ||
	snapshot(gedp, "alias_rotf.s", &before) != BRLCAD_OK ||
	run(gedp, valid_mkrotf) != BRLCAD_OK ||
	snapshot(gedp, "subcmd_rotf.s", &after) != BRLCAD_OK ||
	!BU_STR_EQUAL(bu_vls_cstr(&before), bu_vls_cstr(&after))) {
	bu_log("FAIL: arb mkrotf did not match rfarb: %s\n", bu_vls_cstr(gedp->ged_result_str));
	failures++;
    }

    bu_vls_trunc(&before, 0);
    bu_vls_trunc(&after, 0);

    if (run(gedp, make) != BRLCAD_OK || snapshot(gedp, "editable.s", &before) != BRLCAD_OK) {
	bu_log("FAIL: test ARB creation failed: %s\n", bu_vls_cstr(gedp->ged_result_str));
	failures++;
    }
    if (run(gedp, bad_inside) != BRLCAD_ERROR || object_exists(gedp, "bad_inside.s")) {
	bu_log("FAIL: invalid inside was accepted: %s\n", bu_vls_cstr(gedp->ged_result_str));
	failures++;
    }
    if (run(gedp, bad_adjust) != BRLCAD_ERROR || snapshot(gedp, "editable.s", &after) != BRLCAD_OK ||
	!BU_STR_EQUAL(bu_vls_cstr(&before), bu_vls_cstr(&after))) {
	bu_log("FAIL: invalid adjust modified the stored object: %s\n", bu_vls_cstr(gedp->ged_result_str));
	failures++;
    }

    bu_vls_trunc(&before, 0);
    bu_vls_trunc(&after, 0);
    if (run(gedp, standard_in) != BRLCAD_OK ||
	snapshot(gedp, "adjustable.s", &before) != BRLCAD_OK ||
	run(gedp, wrong_order_adjust) != BRLCAD_ERROR ||
	snapshot(gedp, "adjustable.s", &after) != BRLCAD_OK ||
	!BU_STR_EQUAL(bu_vls_cstr(&before), bu_vls_cstr(&after)) ||
	run_suggestion(gedp, "\nadjust ") != BRLCAD_OK) {
	bu_log("FAIL: wrong-order adjust handling failed: %s\n", bu_vls_cstr(gedp->ged_result_str));
	failures++;
    }

    bu_vls_free(&after);
    bu_vls_free(&before);
    ged_close(gedp);
    bu_file_delete(database_path);
    return failures ? 1 : 0;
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
