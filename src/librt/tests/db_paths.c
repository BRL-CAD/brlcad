/*                       D B _ P A T H S . C
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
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

#include "common.h"

#include "bu/app.h"
#include "raytrace.h"
#include "wdb.h"


int
main(int UNUSED(argc), const char **argv)
{
    const char literal_name[] = "parent/child.s";
    struct db_full_path path;
    struct db_i *dbip;
    struct rt_wdb *wdbp;
    struct wmember members;
    point_t center = VINIT_ZERO;
    int ret = 1;

    bu_setprogname(argv[0]);
    dbip = db_create_inmem();
    if (dbip == DBI_NULL)
	return 1;
    wdbp = wdb_dbopen(dbip, RT_WDB_TYPE_DB_INMEM);
    if (wdbp == RT_WDB_NULL)
	goto done;

    if (mk_sph(wdbp, literal_name, center, 1.0))
	goto done;
    if (mk_sph(wdbp, "child.s", center, 1.0))
	goto done;

    BU_LIST_INIT(&members.l);
    if (!mk_addmember("child.s", &members.l, NULL, WMOP_UNION))
	goto done;
    if (mk_lcomb(wdbp, "parent", &members, 0, NULL, NULL, NULL, 0))
	goto done;

    db_full_path_init(&path);

    if (db_string_to_path(&path, dbip, literal_name) ||
	path.fp_len != 1 ||
	DB_FULL_PATH_CUR_DIR(&path) == RT_DIR_NULL ||
	!BU_STR_EQUAL(DB_FULL_PATH_CUR_DIR(&path)->d_namep, literal_name)) {
	db_free_full_path(&path);
	goto done;
    }
    db_free_full_path(&path);

    db_full_path_init(&path);

    if (db_string_to_path(&path, dbip, "/parent/child.s") ||
	path.fp_len != 2 ||
	DB_FULL_PATH_CUR_DIR(&path) == RT_DIR_NULL ||
	!BU_STR_EQUAL(DB_FULL_PATH_CUR_DIR(&path)->d_namep, "child.s")) {
	db_free_full_path(&path);
	goto done;
    }
    db_free_full_path(&path);

    ret = 0;

done:
    db_close(dbip);
    return ret;
}

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8 cino=N-s
 */
