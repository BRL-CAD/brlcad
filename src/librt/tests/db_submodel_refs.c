/*                 D B _ S U B M O D E L _ R E F S . C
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

#define CHECK(expr) do { if (!(expr)) bu_exit(EXIT_FAILURE, "submodel reference check failed at line %d: %s\n", __LINE__, #expr); } while (0)

struct observations {
    int direct, path, missing, external;
};

static void
reference(struct db_i *UNUSED(db), struct directory *parent, struct directory *child,
	const char *name, db_op_t UNUSED(op), matp_t UNUSED(mat), void *data)
{
    struct observations *seen = (struct observations *)data;
    if (!parent)
	return;
    if (BU_STR_EQUAL(parent->d_namep, "direct")) {
	CHECK(child && BU_STR_EQUAL(child->d_namep, "child.s"));
	++seen->direct;
    } else if (BU_STR_EQUAL(parent->d_namep, "path")) {
	CHECK(child && BU_STR_EQUAL(child->d_namep, "group"));
	++seen->path;
    } else if (BU_STR_EQUAL(parent->d_namep, "missing")) {
	CHECK(!child && BU_STR_EQUAL(name, "absent.s"));
	++seen->missing;
    } else if (BU_STR_EQUAL(parent->d_namep, "external")) {
	++seen->external;
    }
}

int
main(int UNUSED(argc), char **argv)
{
    bu_setprogname(argv[0]);
    struct db_i *db = db_open_inmem();
    CHECK(db);
    struct rt_wdb *wdb = wdb_dbopen(db, RT_WDB_TYPE_DB_INMEM);
    point_t center = VINIT_ZERO;
    CHECK(wdb && !mk_sph(wdb, "child.s", center, 1));
    CHECK(!mk_comb1(wdb, "group", "child.s", 0));
    CHECK(!mk_submodel(wdb, "direct", "", "child.s", 0));
    CHECK(!mk_submodel(wdb, "path", "", "group/child.s", 0));
    CHECK(!mk_submodel(wdb, "missing", "", "absent.s", 0));
    CHECK(!mk_submodel(wdb, "external", "other.g", "child.s", 0));
    struct observations seen = {0};
    CHECK(!db_add_update_nref_clbk(db, reference, &seen));
    db_update_nref(db);
    CHECK(db_rm_update_nref_clbk(db, reference, &seen) == 1);
    CHECK(seen.direct == 1 && seen.path == 1 && seen.missing == 1 && !seen.external);
    CHECK(db_lookup(db, "child.s", LOOKUP_NOISY)->d_nref == 2);
    CHECK(db_lookup(db, "group", LOOKUP_NOISY)->d_nref == 1);
    db_close(db);
    return EXIT_SUCCESS;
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
