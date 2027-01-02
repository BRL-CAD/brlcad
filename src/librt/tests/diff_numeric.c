/*                    D I F F _ N U M E R I C . C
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
#include "rt/db_diff.h"

static int
changed(const char *UNUSED(name), const char *UNUSED(left), const char *UNUSED(right), void *UNUSED(data))
{
    return DIFF_CHANGED;
}

static int
changed3(const char *UNUSED(name), const char *UNUSED(left), const char *UNUSED(base), const char *UNUSED(right), void *UNUSED(data))
{
    return DIFF_CHANGED;
}

static int
conflict(const char *UNUSED(name), const char *UNUSED(left), const char *UNUSED(base), const char *UNUSED(right), void *UNUSED(data))
{
    return DIFF_CONFLICT;
}

int
main(int UNUSED(argc), char **argv)
{
    const struct {
	const char *left, *right;
	double tolerance;
	int expected;
    } cases[] = {
	{"0", "0.75", 1, DIFF_EMPTY},
	{"0", "-0.75", 1, DIFF_EMPTY},
	{"0", "0.75", 0.5, DIFF_CHANGED},
	{"0.000", "0.0001", BN_TOL_DIST, DIFF_EMPTY},
	{"0", "1e-10", 1e-8, DIFF_EMPTY},
	{"9007199254740992", "9007199254740993.0", BN_TOL_DIST, DIFF_CHANGED},
	{"9007199254740992", "9007199254740993e0", BN_TOL_DIST, DIFF_CHANGED},
	{"-9007199254740992", "-9007199254740993.0", BN_TOL_DIST, DIFF_CHANGED},
	{"9.007199254740992e15", "9007199254740993", BN_TOL_DIST, DIFF_CHANGED},
	{"9007199254740991", "9007199254740991.1", BN_TOL_DIST, DIFF_CHANGED},
	{"18446744073709551616", "18446744073709551617.0", BN_TOL_DIST, DIFF_CHANGED},
	{"1e30", "1000000000000000000000000000001e0", BN_TOL_DIST, DIFF_CHANGED},
	{"9007199254740992", "9007199254740992.25", 0.5, DIFF_EMPTY},
	{"9007199254740992", "9007199254740992.75", 0.5, DIFF_CHANGED},
	{"9007199254740992", "9007199254740993e0", 2, DIFF_EMPTY},
	{"9007199254740992", "9007199254740993e0", 1, DIFF_CHANGED},
	{"  +09007199254740993.00 ", "9.007199254740993e15", BN_TOL_DIST, DIFF_EMPTY},
	{"1 9007199254740992 3", "1 9007199254740993.0 3", BN_TOL_DIST, DIFF_CHANGED},
	{"0x20000000000000p0", "0x20000000000001p0", BN_TOL_DIST, DIFF_CHANGED},
	{"0x1.00000000000008p53", "9007199254740993e0", BN_TOL_DIST, DIFF_EMPTY},
	{"0x1p53", "9007199254740992.0", BN_TOL_DIST, DIFF_EMPTY},
	{"0e999999999999999999999", "-0.0", BN_TOL_DIST, DIFF_EMPTY},
	{"1 2", "1 2.0001", BN_TOL_DIST, DIFF_CHANGED},
	{"1 2 3 4", "1 2 3 4.0001", BN_TOL_DIST, DIFF_CHANGED},
	{"1.0junk", "1junk", BN_TOL_DIST, DIFF_CHANGED},
	{"1e-400", "2e-400", BN_TOL_DIST, DIFF_CHANGED},
	{"nan", "NaN", BN_TOL_DIST, DIFF_CHANGED}
    };
    int failures = 0;
    bu_setprogname(argv[0]);
    for (size_t i = 0; i < sizeof(cases)/sizeof(cases[0]); ++i) {
	for (int swapped = 0; swapped < 2; ++swapped) {
	    struct bu_attribute_value_set left = BU_AVS_INIT_ZERO, right = BU_AVS_INIT_ZERO;
	    struct bn_tol tol = BN_TOL_INIT_TOL;
	    tol.dist = cases[i].tolerance;
	    tol.dist_sq = tol.dist * tol.dist;
	    bu_avs_add(&left, "value", swapped ? cases[i].right : cases[i].left);
	    bu_avs_add(&right, "value", swapped ? cases[i].left : cases[i].right);
	    int state = db_avs_diff(&left, &right, &tol, NULL, NULL, changed, NULL, NULL);
	    if (state != cases[i].expected) {
		bu_log("Incorrect numeric comparison: %s / %s (tolerance %g)\n", cases[i].left, cases[i].right, tol.dist);
		++failures;
	    }
	    bu_avs_free(&left);
	    bu_avs_free(&right);
	}
    }
    struct bu_attribute_value_set left = BU_AVS_INIT_ZERO, base = BU_AVS_INIT_ZERO, right = BU_AVS_INIT_ZERO;
    struct bn_tol tol = BN_TOL_INIT_TOL;
    bu_avs_add(&base, "serial", "9007199254740992");
    bu_avs_add(&left, "serial", "9007199254740993.0");
    bu_avs_add(&right, "serial", "9007199254740992e0");
    failures += db_avs_diff3(&left, &base, &right, &tol, NULL, NULL, changed3, conflict, NULL, NULL) != DIFF_CHANGED;
    bu_avs_add(&right, "serial", "9007199254740994e0");
    failures += db_avs_diff3(&left, &base, &right, &tol, NULL, NULL, changed3, conflict, NULL, NULL) != DIFF_CONFLICT;
    bu_avs_free(&left);
    bu_avs_free(&base);
    bu_avs_free(&right);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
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
