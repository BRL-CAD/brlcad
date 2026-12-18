/*                          D W I N . C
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
/** @file dwin.c
 *
 * Extract sliding windows of double values.
 * Apply window functions if desired.
 *
 */

#include "common.h"

#include <errno.h>
#include <limits.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "bio.h"

#include "bu/app.h"
#include "bu/str.h"
#include "bu/exit.h"
#include "bu/malloc.h"
#include "cv.h"


enum { BSIZE = 16 * 1024 };

static int
parse_width(const char *arg)
{
    char *end = NULL;
    long width;

    errno = 0;
    width = strtol(arg, &end, 10);
    if (!arg[0] || end == arg || *end || errno || width < 1 ||
	width > BSIZE || width > INT_MAX)
	bu_exit(1, "dwin: width must be an integer from 1 through %d\n", BSIZE);
    return (int)width;
}


static int
parse_step(const char *arg, int width)
{
    char *end = NULL;
    double parsed;

    errno = 0;
    parsed = strtod(arg, &end);
    if (!arg[0] || end == arg || *end || errno || !isfinite(parsed) ||
	parsed <= 0.0)
	bu_exit(1, "dwin: step must be a positive finite number\n");
    if (parsed < 1.0)
	parsed *= width;
    if (parsed < 1.0 || parsed > INT_MAX)
	bu_exit(1, "dwin: step resolves outside the integer range\n");
    return (int)parsed;
}


int
main(int argc, char *argv[])
{
    static const char usage[] =
	"Usage: dwin [options] [width (1024)] [step (width)] <inputfile >outputfile\n"
	"\n"
	"Options:\n"
	"  -w  apply window (80% split Cosine)\n"
	"  -H  apply Hamming window\n"
	"  -b  apply Bartlett window (triangle)\n"
	"  -B  apply bias window (half triangle)\n"
	"  -e  start first sample at end of buffer\n"
	"  -m  start first sample at middle of buffer\n";
    enum { DEFAULT_WIDTH = 1024 };
    const double taper_fraction = 0.80;
    int hamming = 0, bartlett = 0, bias = 0, window = 0;
    int endwin = 0, midwin = 0;
    size_t width, step, used;
    double *samples;
    double *weights = NULL;
    double *tapered = NULL;

    bu_setprogname(argv[0]);
    if (isatty(fileno(stdin)) || isatty(fileno(stdout)))
	bu_exit(1, "%s", usage);

    while (argc > 1 && argv[1][0] == '-') {
	if (BU_STR_EQUAL(argv[1], "-w")) {
	    window = 1;
	} else if (BU_STR_EQUAL(argv[1], "-H")) {
	    hamming = window = 1;
	} else if (BU_STR_EQUAL(argv[1], "-b")) {
	    bartlett = window = 1;
	} else if (BU_STR_EQUAL(argv[1], "-B")) {
	    bias = window = 1;
	} else if (BU_STR_EQUAL(argv[1], "-e")) {
	    endwin = 1;
	} else if (BU_STR_EQUAL(argv[1], "-m")) {
	    midwin = 1;
	} else {
	    if (!BU_STR_EQUAL(argv[1], "-h") && !BU_STR_EQUAL(argv[1], "-?"))
		fprintf(stderr, "dwin: illegal option %s\n", argv[1]);
	    bu_exit(1, "%s", usage);
	}
	argc--;
	argv++;
    }
    if (argc > 3)
	bu_exit(1, "%s", usage);
    width = argc > 1 ? (size_t)parse_width(argv[1]) : DEFAULT_WIDTH;
    step = argc > 2 ? (size_t)parse_step(argv[2], (int)width) : width;
    if (setmode(fileno(stdin), O_BINARY) == -1 || setmode(fileno(stdout), O_BINARY) == -1)
	bu_exit(1, "dwin: cannot set binary stream mode\n");

    used = endwin ? width - 1 : midwin ? width / 2 : 0;
    samples = (double *)bu_calloc(width, sizeof(*samples), "window samples");
    if (window) {
	const enum cv_window_kind kind = hamming ? CV_WINDOW_HAMMING :
	    bartlett ? CV_WINDOW_BARTLETT : bias ? CV_WINDOW_BIAS : CV_WINDOW_SPLIT_COSINE;
	weights = (double *)bu_malloc(width * sizeof(*weights), "window weights");
	tapered = (double *)bu_malloc(width * sizeof(*tapered), "tapered samples");
	if (cv_window_weights(weights, width, kind, taper_fraction))
	    bu_exit(1, "dwin: invalid window coefficients\n");
    }

    for (;;) {
	const double *output = samples;
	used += fread(samples + used, sizeof(*samples), width - used, stdin);
	if (ferror(stdin))
	    bu_exit(1, "dwin: error reading stdin\n");
	if (!used)
	    break;
	memset(samples + used, 0, (width - used) * sizeof(*samples));
	if (weights) {
	    for (size_t index = 0; index < width; index++)
		tapered[index] = samples[index] * weights[index];
	    output = tapered;
	}
	if (fwrite(output, sizeof(*output), width, stdout) != width)
	    bu_exit(1, "dwin: error writing stdout\n");
	if (used < width)
	    break;

	if (step < used) {
	    used -= step;
	    memmove(samples, samples + step, used * sizeof(*samples));
	} else {
	    size_t skip = step - used;
	    used = 0;
	    while (skip) {
		const size_t request = skip < width ? skip : width;
		const size_t got = fread(samples, sizeof(*samples), request, stdin);
		if (got != request)
		    break;
		skip -= got;
	    }
	}
    }
    if (fflush(stdout) == EOF)
	bu_exit(1, "dwin: error writing stdout\n");
    if (weights) {
	bu_free(weights, "window weights");
	bu_free(tapered, "tapered samples");
    }
    bu_free(samples, "window samples");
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
