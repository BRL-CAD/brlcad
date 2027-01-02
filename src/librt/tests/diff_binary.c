/*                    D I F F _ B I N A R Y . C
 * BRL-CAD
 *
 * Copyright (c) 2014-2026 United States Government as represented by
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
#include "rt/db_diff.h"
#include "wdb.h"

/* Exercise the compatibility entry points as well as their shared importer. */
#if defined(_MSC_VER)
#  pragma warning(disable: 4996)
#elif defined(__GNUC__)
#  pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif

static struct db_i *
revision(unsigned char last)
{
    struct db_i *db = db_open_inmem();
    struct rt_wdb *wdb = db ? wdb_dbopen(db, RT_WDB_TYPE_DB_INMEM) : NULL;
    unsigned char data[] = {1, 2, 3, last};
    if (!wdb || mk_binunif(wdb, "bytes", data, WDB_BINUNIF_UINT8, sizeof(data)))
	bu_exit(EXIT_FAILURE, "Cannot create binary comparison fixture\n");
    return db;
}

int
main(int UNUSED(argc), char **argv)
{
    struct db_i *base, *left, *right;
    struct bn_tol tol = BN_TOL_INIT_TOL;
    struct diff_result result;
    int failed = 0;
    bu_setprogname(argv[0]);
    base = revision(4);
    left = revision(4);
    right = revision(5);
    diff_init_result(&result, &tol, "bytes");
    int status = db_diff_dp(base, left, db_lookup(base, "bytes", LOOKUP_NOISY),
	    db_lookup(left, "bytes", LOOKUP_NOISY), &tol, DB_COMPARE_PARAM, &result);
    failed |= status != DIFF_UNCHANGED;
    diff_free_result(&result);
    diff_init_result(&result, &tol, "bytes");
    status = db_diff_dp(base, right, db_lookup(base, "bytes", LOOKUP_NOISY),
	    db_lookup(right, "bytes", LOOKUP_NOISY), &tol, DB_COMPARE_PARAM, &result);
    failed |= status < 0 || !(status & DIFF_CHANGED);
    diff_free_result(&result);
    diff_init_result(&result, &tol, "bytes");
    status = db_diff3_dp(left, base, right, db_lookup(left, "bytes", LOOKUP_NOISY),
	    db_lookup(base, "bytes", LOOKUP_NOISY), db_lookup(right, "bytes", LOOKUP_NOISY),
	    &tol, DB_COMPARE_PARAM, &result);
    failed |= status < 0 || !(status & DIFF_CHANGED) || (status & DIFF_CONFLICT);
    diff_free_result(&result);
    db_close(base);
    db_close(left);
    db_close(right);
    if (failed)
	bu_log("Incorrect binary comparison result\n");
    return failed ? EXIT_FAILURE : EXIT_SUCCESS;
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
