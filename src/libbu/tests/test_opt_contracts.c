/*            T E S T _ O P T _ C O N T R A C T S . C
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
/** @file test_opt_contracts.c
 *
 */

#include "common.h"

#include <limits.h>
#include <stdio.h>

#include "test_api.h"


static int
empty_numeric_values_are_rejected(void)
{
    const char *arguments[] = {""};
    int int_value = 1;
    long long_value = 1;
    fastf_t fastf_value = 1.0;

    return bu_opt_int(NULL, 1, arguments, &int_value) == -1
	&& int_value == 1
	&& bu_opt_long(NULL, 1, arguments, &long_value) == -1
	&& long_value == 1
	&& bu_opt_long_hex(NULL, 1, arguments, &long_value) == -1
	&& long_value == 1
	&& bu_opt_fastf_t(NULL, 1, arguments, &fastf_value) == -1
	&& EQUAL(fastf_value, 1.0);
}


static int
int_minimum_is_accepted(void)
{
    char int_minimum[sizeof(int) * CHAR_BIT + 2];
    const char *arguments[] = {int_minimum};
    int value = 0;
    int text_length;

    text_length = snprintf(int_minimum, sizeof(int_minimum), "%d", INT_MIN);
    if (text_length < 0 || (size_t)text_length >= sizeof(int_minimum))
	return 0;

    return bu_opt_int(NULL, 1, arguments, &value) == 1 && value == INT_MIN;
}


static int
negative_float_overflow_is_rejected(void)
{
    const char *arguments[] = {"-3.5e38"};
    fastf_t value = 1.0;

    if (sizeof(fastf_t) != sizeof(float))
	return 1;

    return bu_opt_fastf_t(NULL, 1, arguments, &value) == -1 && EQUAL(value, 1.0);
}


static int
test_opt_contracts(void)
{
    int errors = 0;

    TEST_API_CHECK(empty_numeric_values_are_rejected(),
	"numeric option callbacks should reject empty values");
    TEST_API_CHECK(int_minimum_is_accepted(),
	"bu_opt_int should accept INT_MIN");
    TEST_API_CHECK(negative_float_overflow_is_rejected(),
	"bu_opt_fastf_t should reject negative float overflow");

    return errors ? BRLCAD_ERROR : BRLCAD_OK;
}


int
main(int UNUSED(argc), char *argv[])
{
    if (bu_getprogname()[0] == '\0') {
	bu_setprogname(argv[0]);
    }

    return test_opt_contracts();
}
