/*                 D B _ V I S I B I L I T Y . C
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */

#include "common.h"

#include "bu/app.h"
#include "raytrace.h"
#include "wdb.h"

#define CHECK(expr) do { if (!(expr)) bu_exit(EXIT_FAILURE, "DB5 visibility check failed at line %d: %s\n", __LINE__, #expr); } while (0)

int
main(int UNUSED(argc), char **argv)
{
    bu_setprogname(argv[0]);
    struct db_i *db = db_open_inmem();
    CHECK(db);
    struct rt_wdb *writer = wdb_dbopen(db, RT_WDB_TYPE_DB_INMEM);
    point_t center = VINIT_ZERO;
    CHECK(writer && !mk_sph(writer, "test.s", center, 1));
    struct directory *dp = db_lookup(db, "test.s", LOOKUP_NOISY);
    CHECK(dp);
    for (int hidden = 1; hidden >= 0; --hidden) {
	struct rt_db_internal ip = RT_DB_INTERNAL_INIT_ZERO;
	CHECK(rt_db_get_internal(&ip, dp, db, NULL) == ID_ELL);
	if (hidden)
	    dp->d_flags |= RT_DIR_HIDDEN;
	else
	    dp->d_flags &= ~RT_DIR_HIDDEN;
	bu_avs_add(&ip.idb_avs, "tag", "preserved");
	struct rt_ell_internal *ell = (struct rt_ell_internal *)ip.idb_ptr;
	ell->v[X] = hidden ? 2 : 3;
	CHECK(!rt_db_put_internal(dp, db, &ip));
	struct bu_external ext = BU_EXTERNAL_INIT_ZERO;
	struct db5_raw_internal raw;
	CHECK(!db_get_external(&ext, dp, db));
	CHECK(db5_get_raw_internal_ptr(&raw, ext.ext_buf));
	CHECK((raw.h_name_hidden != 0) == (hidden != 0));
	bu_free_external(&ext);
	CHECK(rt_db_get_internal(&ip, dp, db, NULL) == ID_ELL);
	CHECK(BU_STR_EQUAL(bu_avs_get(&ip.idb_avs, "tag"), "preserved"));
	ell = (struct rt_ell_internal *)ip.idb_ptr;
	CHECK(EQUAL(ell->v[X], hidden ? 2 : 3));
	rt_db_free_internal(&ip);
    }
    db_close(db);
    return 0;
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
