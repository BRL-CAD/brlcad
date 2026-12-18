/*                        D S T A T S . C
 * BRL-CAD
 *
 * Copyright (c) 1986-2026 United States Government as represented by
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
/** @file dstats.c
 *
 * Report streaming statistics of doubles or signed/unsigned 16-bit samples.
 *
 */

#include "common.h"

#include <math.h>
#include "bio.h"

#include "bu/app.h"
#include "bu/getopt.h"
#include "bu/str.h"
#include "bu/exit.h"
#include "cv.h"

int
main(int argc, char *argv[])
{
    enum { BUFFER_SAMPLES = 1024 };
    union {
	double doubles[BUFFER_SAMPLES];
	int16_t shorts[BUFFER_SAMPLES];
	uint16_t ushorts[BUFFER_SAMPLES];
    } buffer;
    const enum cv_sample_type type = SIG_STATS_TYPE;
    const size_t sample_size = type == CV_SAMPLE_DOUBLE ? sizeof(double) : sizeof(int16_t);
    const char *progname;
    FILE *input = stdin;
    struct cv_stats stats = {0};
    double variance = NAN;
    size_t count;
    int file_arg = 1;

    bu_setprogname(argv[0]);
    progname = bu_getprogname();

    int help;
    if (type == CV_SAMPLE_DOUBLE) {
	help = argc > 1 && (BU_STR_EQUAL(argv[1], "-h") || BU_STR_EQUAL(argv[1], "-?"));
    } else {
	bu_opterr = 0;
	help = bu_getopt(argc, argv, "h?") != -1;
	file_arg = bu_optind;
    }
    if (help || (file_arg >= argc && isatty(fileno(stdin)) &&
		 (type != CV_SAMPLE_DOUBLE || isatty(fileno(stdout))))) {
	bu_exit(1, "Usage: %s %s\n", progname, type == CV_SAMPLE_DOUBLE ? "[file.doubles]" : "[ file ]");
    }
    if (file_arg < argc) {
	input = fopen(argv[file_arg], "rb");
	if (!input)
	    bu_exit(1, "%s: can't open %s\n", progname, argv[file_arg]);
    } else if (setmode(fileno(input), O_BINARY) == -1) {
	bu_exit(1, "%s: cannot set binary input mode\n", progname);
    }

    while ((count = fread(&buffer, sample_size, BUFFER_SAMPLES, input)) > 0) {
	if (cv_stats_update(&stats, &buffer, count, type))
	    bu_exit(1, "%s: non-finite sample or statistics overflow\n", progname);
    }
    if (ferror(input))
	bu_exit(1, "%s: error reading input\n", progname);
    if (input != stdin)
	fclose(input);
    if (!stats.count)
	bu_exit(1, "%s: no samples\n", progname);

    if (type == CV_SAMPLE_DOUBLE) {
	double side = sqrt((double)stats.count);
	if (cv_stats_variance(&stats, 0, &variance))
	    bu_exit(1, "%s: undefined population variance\n", progname);
	printf("Values  %14zu (%.0f x %.0f)\n", stats.count, side, side);
	printf("Min     %14.6g\n", stats.min);
	printf("Max     %14.6g\n", stats.max);
	printf("Mean    %14.6g\n", stats.mean);
	printf("s.d.    %14.6g\n", sqrt(variance));
	printf("Var     %14.6g\n", variance);
    } else {
	if (stats.count > 1 && cv_stats_variance(&stats, 1, &variance))
	    bu_exit(1, "%s: undefined sample variance\n", progname);
	printf("   Num: %g\n   Min: %.0f\n   Max: %.0f\n   Sum: %g\n  Mean: %g\nSStdev: %g\n",
	       (double)stats.count, stats.min, stats.max, stats.sum, stats.mean, sqrt(variance));
    }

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
