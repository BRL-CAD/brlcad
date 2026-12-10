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


int
ged_put_core(struct ged *gedp, int argc, const char *argv[])
{
    struct rt_db_internal intern;
    const struct rt_functab *ftp;
    int force = 0;
    int i;
    int object_arg = 1;
    int type_arg;
    char *name;
    char type[16];
    static const char *usage = "[-f] object type attrs";

    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_READ_ONLY(gedp, BRLCAD_ERROR);
    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    /* initialize result */
    bu_vls_trunc(gedp->ged_result_str, 0);

    /* must be wanting help */
    if (argc == 1) {
	bu_vls_printf(gedp->ged_result_str, "Usage: %s %s", argv[0], usage);
	return GED_HELP;
    }

    if (argc > 1 && (BU_STR_EQUAL(argv[1], "-f") || BU_STR_EQUAL(argv[1], "--force"))) {
	force = 1;
	object_arg++;
    }
    type_arg = object_arg + 1;

    if (argc <= type_arg) {
	bu_vls_printf(gedp->ged_result_str, "Usage: %s %s", argv[0], usage);
	return BRLCAD_ERROR;
    }

    name = (char *)argv[object_arg];

    if (db_lookup(gedp->dbip, name, LOOKUP_QUIET) != RT_DIR_NULL) {
	bu_vls_printf(gedp->ged_result_str, "%s already exists", name);
	return BRLCAD_ERROR;
    }

    RT_DB_INTERNAL_INIT(&intern);

    for (i = 0; argv[type_arg][i] != 0 && i < 15; i++) {
	type[i] = isupper((int)argv[type_arg][i]) ? tolower((int)argv[type_arg][i]) :
	    argv[type_arg][i];
    }
    type[i] = 0;

    ftp = rt_get_functab_by_label(type);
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
		argc-type_arg-1, argv+type_arg+1) & BRLCAD_ERROR) {
	rt_db_free_internal(&intern);
	return BRLCAD_ERROR;
    }

    if (!force && intern.idb_type == ID_ARB8) {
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

#define GED_PUT_COMMANDS(X, XID) \
    X(put, ged_put_core, GED_CMD_DEFAULT) \

GED_DECLARE_COMMAND_SET(GED_PUT_COMMANDS)
GED_DECLARE_PLUGIN_MANIFEST("libged_put", 1, GED_PUT_COMMANDS)

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
