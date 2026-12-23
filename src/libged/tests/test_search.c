/*                   T E S T _ S E A R C H . C
 * BRL-CAD
 *
 * Copyright (c) 2018-2026 United States Government as represented by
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
/** @file test_search.c
 *
 * Brief description
 *
 */

#include "common.h"

#include <stdio.h>
#include <string.h>
#include <bu.h>
#include <ged.h>

#define MAX_PARTS 12 // note: known max number of \n separated results for test file 'search_tests.g'

typedef struct {
    char* arr[MAX_PARTS + 1];
    int count;
} split_data;

split_data split_newline(char* input) {
    split_data ret = {{NULL}, 0};

    ret.arr[ret.count++] = input;
    char* ptr = input;
    while (*ptr && ret.count < MAX_PARTS) {
	if (*ptr == '\n') {
	    *ptr = 0;
	    ret.arr[ret.count++] = ptr + 1;
	}
	ptr++;
    }

    // make sure we're null terminated
    if (!*ret.arr[ret.count - 1]) {
	ret.arr[--ret.count] = 0;
    } else {
	ret.arr[ret.count] = 0;
    }

    return ret;
}

int run_search_check_count(struct ged *dbp, int expected_count, int num_args, ...) {
    const char *cmd[6] = {"search", NULL, NULL, NULL, NULL, NULL};
    va_list args;
    va_start(args, num_args);

    for (int i = 1; i < num_args + 1; i++) {	// offset start by 1 so 'search' is first in cmd array
	cmd[i] = va_arg(args, char*);
    }

    int ged_ret = ged_exec_search(dbp, num_args + 1, cmd);
    if (ged_ret) {
	printf("ERROR: bad return for %s\n", *cmd);
	return ged_ret;
    }
    split_data split_ret = split_newline(bu_vls_addr(dbp->ged_result_str));
    if (split_ret.count != expected_count) {
	printf("ERROR: incorrect number of results for %s\nExpected: [%d] but got [%d]\n", *cmd, expected_count, split_ret.count);
	return 1;
    }

    return 0;
}

static int
run_search_options(struct ged *gedp, const char *args[])
{
    int argc = 0;

    while (args[argc])
	argc++;
    return ged_exec_search(gedp, argc, args);
}


static int
check_search_options(struct ged *gedp)
{
    enum { MAX_ARGS = 8 };
    const struct search_options_case {
	const char *args[MAX_ARGS];
	const char *equivalent[MAX_ARGS];
    } cases[] = {
	{{"search", "-v", "-v", "/", "-type", "region", NULL},
	 {"search", "-vv", "/", "-type", "region", NULL}},
	{{"search", "-v", "-v", "-v", "/", "-type", "region", NULL},
	 {"search", "-vvv", "/", "-type", "region", NULL}},
	{{"search", "-vv", "-vv", "/", "-type", "region", NULL},
	 {"search", "-vv", "/", "-type", "region", NULL}},
	{{"search", "-v", "-vv", "/", "-type", "region", NULL},
	 {"search", "-vv", "/", "-type", "region", NULL}},
	{{"search", "-vv", "-v", "/", "-type", "region", NULL},
	 {"search", "-vvv", "/", "-type", "region", NULL}},
	{{"search", "-Q", "|", NULL}, {"search", "|", NULL}},
	{{"search", "-a", "-a", "|", NULL}, {"search", "-a", "|", NULL}},
	{{"search", "-?", NULL}, {"search", "-h", NULL}}
    };
    int failures = 0;

    for (size_t case_index = 0; case_index < sizeof(cases) / sizeof(cases[0]); case_index++) {
	struct search_options_case test_case = cases[case_index];
	int ret = run_search_options(gedp, test_case.args);
	char *result = bu_strdup(bu_vls_cstr(gedp->ged_result_str));
	int equivalent_ret = run_search_options(gedp, test_case.equivalent);
	if (ret != BRLCAD_OK || equivalent_ret != BRLCAD_OK ||
	    !BU_STR_EQUAL(result, bu_vls_cstr(gedp->ged_result_str))) {
	    bu_log("FAIL: search option compatibility case %zu\n", case_index);
	    failures++;
	}
	bu_free(result, "search result");
    }

    return failures;
}


int
main(int ac, char *av[]) {
    struct ged *dbp;

    split_data split_ret;

    bu_setprogname(av[0]);

    // check usage
    if (ac != 2) {
	printf("Usage: %s file.g\n", av[0]);
	return 1;
    }
    if (!bu_file_exists(av[1], NULL)) {
	printf("ERROR: [%s] does not exist, expecting .g file\n", av[1]);
	return 2;
    }

    dbp = ged_open("db", av[1], 1);

    int curr_test = 0;
    int ret_code = 0;
    while (++curr_test) {
	switch (curr_test)
	{
	    case 1:
		// Generic searches
		// TODO: check something more concrete than just number of newline separated results
		ret_code += run_search_check_count(dbp, 8, 1, ".");
		ret_code += run_search_check_count(dbp, 10, 1, "/");
		ret_code += run_search_check_count(dbp, 8, 1, "|");
		break;
	    case 2:
		// -type region
		ret_code += run_search_check_count(dbp, 3, 3, ".", "-type", "region");
		ret_code += run_search_check_count(dbp, 3, 2, "-type", "region");
		break;
	    case 3:
		{
		    // verbosity
		    const char *cmd[6] = {"search", "-v", ".", "-type", "region", NULL};
		    ged_exec_search(dbp, 5, cmd);
		    split_ret = split_newline(bu_vls_addr(dbp->ged_result_str));

		    if (!split_ret.count) {
			printf("ERROR: split_ret.count == 0");
			ret_code = 1;
			break;
		    }
		    if (split_ret.arr[split_ret.count - 1][1] != '3') {
			printf("ERROR: bad -v result. Got \"%s\", expected [%s]\n", split_ret.arr[split_ret.count - 1], "3");
			ret_code = 1;
			break;
		    }

		    // max verbosity
		    cmd[1] = "-vvv";
		    cmd[2] = "/";
		    ged_exec_search(dbp, 5, cmd);
		    split_ret = split_newline(bu_vls_addr(dbp->ged_result_str));
		    if (split_ret.count) {
			// should see union 'u' as second char of first search result
			char chk_u = split_ret.arr[0][1];
			// should see region 'r' as second to last char of first search result
			char chk_r = split_ret.arr[0][strnlen(split_ret.arr[0], 30) - 2];
			if (chk_u != 'u') {
			    printf("ERROR: bad -vv result. Got \"%s\", expected [%s]\n", split_ret.arr[0], "/u");
			    ret_code = 1;
			    break;
			}
			if (chk_r != 'r') {
			    printf("ERROR: bad -vvv result. Got \"%s\", expected [%s]\n", split_ret.arr[0], "(r)");
			    ret_code = 1;
			    break;
			}
		    } else {
			printf("ERROR: split_ret.count == 0");
			ret_code = 1;
			break;
		    }
		    break;
		}
	    case 4:
		/* Quiet mode suppresses invalid-plan diagnostics, not valid
		 * search results.  Non-quiet parse failures must propagate. */
		ret_code += run_search_check_count(dbp, 8, 2, "-Q", "|");
		{
		    const char *bad_cmd[] = {"search", ".", "-exec", "expr", "1", NULL};
		    const char *quiet_bad_cmd[] = {"search", "-Q", ".", "-exec", "expr", "1", NULL};
		    if (ged_exec_search(dbp, 5, bad_cmd) != BRLCAD_ERROR) {
			printf("ERROR: malformed search plan did not return BRLCAD_ERROR\n");
			ret_code = 1;
		    }
		    if (ged_exec_search(dbp, 6, quiet_bad_cmd) != BRLCAD_OK) {
			printf("ERROR: quiet malformed search plan did not return BRLCAD_OK\n");
			ret_code = 1;
		    }
		}
		break;
	    case 5:
		/* Plan argv elements must survive reconstruction before librt
		 * parses them, including whitespace, quotes, and backslashes. */
		ret_code += run_search_check_count(dbp, 0, 3, "|", "-name", "not a name");
		ret_code += run_search_check_count(dbp, 0, 3, "|", "-name", "not\"a\"name");
		ret_code += run_search_check_count(dbp, 0, 3, "|", "-name", "not\\a\\name");
		ret_code += run_search_check_count(dbp, 0, 3, "|", "-name", "");
		break;
	    case 6:
		ret_code += check_search_options(dbp);
		/* Predicate values must not become global options when the
		 * search path is omitted. */
		ret_code += run_search_check_count(dbp, 0, 2, "-name", "-v");
		ret_code += run_search_check_count(dbp, 0, 2, "-name", "-Q");
		ret_code += run_search_check_count(dbp, 0, 2, "-name", "-h");
		break;
	    default:
		goto finish_tests;
		break;
	}
	if (ret_code) {
	    printf("[test_search]: test [%d] failed\n", curr_test);
	    break;
	}
    }

finish_tests:
    ged_close(dbp);

    return ret_code;
}

/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
