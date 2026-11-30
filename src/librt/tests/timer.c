/*                         T I M E R . C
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
/** @file timer.c
 *
 */

#include "common.h"

#include <string.h>

#include "bu/app.h"
#include "raytrace.h"


static int
test_read_timer_bounds(void)
{
    char untouched[128];
    char text[128];

    memset(untouched, 'x', sizeof(untouched));
    rt_prep_timer();

    (void)rt_read_timer(untouched + 32, 0);
    if (untouched[32] != 'x')
	return -1;

    (void)rt_read_timer(untouched + 32, -1);
    if (untouched[32] != 'x')
	return -1;

    (void)rt_read_timer(text, (int)sizeof(text));
    return memchr(text, '\0', sizeof(text)) ? 0 : -1;
}


int
main(int UNUSED(argc), const char **argv)
{
    bu_setprogname(argv[0]);

    return test_read_timer_bounds();
}
