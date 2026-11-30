/*                         T E S T _ S P M . C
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

#include "bn/spm.h"
#include "test_util.h"


static int
test_spm(void)
{
    const char *test = "spm";
    enum {
	equator_points = 4,
	element_size = 3
    };
    const int invalid_point_counts[] = {0, equator_points - 1, equator_points + 1};
    const double sample_u = 0.25;
    const double sample_v = 0.25;
    unsigned char input[element_size] = {1, 2, 3};
    unsigned char output[element_size] = {0, 0, 0};
    bn_spm_map_t *map = NULL;
    size_t i;
    int failures = 0;

    for (i = 0; i < sizeof(invalid_point_counts) / sizeof(invalid_point_counts[0]); i++) {
	map = bn_spm_init(invalid_point_counts[i], element_size);
	if (map) {
	    report_failure(test, "bn_spm_init accepted invalid equator count %d", invalid_point_counts[i]);
	    failures++;
	    bn_spm_free(map);
	}
    }

    map = bn_spm_init(equator_points, 0);
    if (map) {
	report_failure(test, "bn_spm_init accepted a zero element size");
	failures++;
	bn_spm_free(map);
    }

    map = bn_spm_init(equator_points, element_size);
    if (!map) {
	report_failure(test, "bn_spm_init rejected a valid map configuration");
	return failures + 1;
    }

    bn_spm_write(map, input, sample_u, sample_v);
    bn_spm_read(map, output, sample_u, sample_v);
    if (memcmp(input, output, sizeof(input)) != 0) {
	report_failure(test, "sphere-map read/write did not round-trip an element");
	failures++;
    }

    bn_spm_free(map);
    bn_spm_free(NULL);

    return failures;
}


int
main(int argc, char *argv[])
{
    bu_setprogname(argv[0]);
    return bn_api_single(argc, argv, "spm", test_spm);
}
