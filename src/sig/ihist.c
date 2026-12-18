/*                         I H I S T . C
 * BRL-CAD
 *
 * Copyright (c) 2004-2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */
/** @file ihist.c
 *
 */

#include "common.h"

#include "bio.h"

#include "bu/app.h"
#include "bu/str.h"
#include "bu/exit.h"
#include "bu/malloc.h"
#include "cv.h"


int
main(int argc, char *argv[])
{
    static const char usage[] = "Usage: ihist [-v] < shorts\n";

    enum { SAMPLE_BITS = 16, BUFFER_SAMPLES = 1024 };
    size_t count, total = 0, levels = 0;
    size_t bits[SAMPLE_BITS] = {0};
    size_t *bins;
    int16_t buffer[BUFFER_SAMPLES];

    int verbose = 0;

    bu_setprogname(argv[0]);

    while (argc > 1) {
	if (BU_STR_EQUAL(argv[1], "-v")) {
	    verbose++;
	} else
	    break;
	argc--;
	argv++;
    }
    if (argc > 1 || isatty(fileno(stdin))) {
	bu_exit(1, "%s", usage);
    }

    if (setmode(fileno(stdin), O_BINARY) == -1)
	bu_exit(1, "ihist: cannot set binary input mode\n");
    bins = (size_t *)bu_calloc(CV_INT16_LEVELS, sizeof(*bins), "sample histogram");
    while ((count = fread(buffer, sizeof(*buffer), BUFFER_SAMPLES, stdin)) > 0) {
	if (count > SIZE_MAX - total || cv_histogram_int16(bins, buffer, count))
	    bu_exit(1, "ihist: histogram overflow\n");
	total += count;
    }
    if (ferror(stdin))
	bu_exit(1, "ihist: error reading input\n");
    if (!total)
	bu_exit(1, "ihist: no samples\n");

    size_t min_bin = 0;
    size_t max_bin = CV_INT16_LEVELS - 1;
    while (!bins[min_bin])
	min_bin++;
    while (!bins[max_bin])
	max_bin--;
    printf("%zu values\n", total);
    printf("Max = %d\n", (int)max_bin + INT16_MIN);
    printf("Min = %d\n", (int)min_bin + INT16_MIN);

    printf("Bits\n");
    for (size_t bin = min_bin; bin <= max_bin; bin++) {
	const uint16_t sample = (uint16_t)((int)bin + INT16_MIN);
	if (!bins[bin])
	    continue;
	levels++;
	for (int bit = 0; bit < SAMPLE_BITS; bit++) {
	    if (sample & (1u << bit))
		bits[bit] += bins[bin];
	}
    }
    for (int bit = 0; bit < SAMPLE_BITS; bit++)
	printf("%8d: %10zu (%f)\n", bit, bits[bit], (double)bits[bit] / (double)total);

    printf("%zu levels used (%04.2f %%)\n", levels, (double)levels / CV_INT16_LEVELS * 100.0);
    if (verbose) {
	for (size_t bin = min_bin; bin <= max_bin; bin++) {
	    if (bins[bin])
		printf("%d %zu\n", (int)bin + INT16_MIN, bins[bin]);
	}
    }

    bu_free(bins, "sample histogram");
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
