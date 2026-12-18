/*                         D A U T O . C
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
/** @file dauto.c
 *
 * Compute the autocorrelation function of doubles.  Given L elements
 * at a time, data[0..L-1], we estimate the autocorrelation at lag 0,
 * through lag L-1, r[0..L-1].  The first value is based on L samples,
 * the last on only one.  Zeros are assumed outside of the range of an
 * input record.
 *
 */

#include "common.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "bio.h"

#include "bu/app.h"
#include "bu/exit.h"
#include "bu/malloc.h"
#include "cv.h"

enum sig_analysis_kind {
    SIG_ANALYSIS_AUTOCORRELATION,
    SIG_ANALYSIS_CENTER_CLIPPED,
    SIG_ANALYSIS_AMDF,
    SIG_ANALYSIS_PEAK
};

static double
max_magnitude(const double *samples, size_t count)
{
    double max = 0.0;
    for (size_t index = 0; index < count; index++) {
	double magnitude = fabs(samples[index]);
	if (magnitude > max)
	    max = magnitude;
    }
    return max;
}

static void
center_clip(double *samples, size_t count)
{
    const double clipping_fraction = 0.6;
    const size_t last_third = count - (count / 3 + (count % 3 != 0));
    double threshold = clipping_fraction * fmin(max_magnitude(samples, count / 2),
						max_magnitude(samples + last_third, count - last_third));
    for (size_t index = 0; index < count; index++)
	samples[index] = samples[index] > threshold ? 1.0 : samples[index] < -threshold ? -1.0 : 0.0;
}

int
main(int argc, char *argv[])
{
    enum { DEFAULT_WIDTH = 512, LEGACY_MAX_WIDTH = 2048, FIRST_PEAK = 5, AMDF_OFFSET = 1024 };
    const enum sig_analysis_kind kind = SIG_ANALYSIS_KIND;
    const char *progname;
    size_t width = DEFAULT_WIDTH;
    size_t count;
    double *samples, *result;

    bu_setprogname(argv[0]);
    progname = bu_getprogname();
    if (argc > 2 || isatty(fileno(stdin)) ||
	(kind != SIG_ANALYSIS_PEAK && isatty(fileno(stdout))))
	bu_exit(1, "Usage: %s [window_size (%d)] < doubles > doubles\n", progname, DEFAULT_WIDTH);
    if (argc == 2) {
	char *end;
	errno = 0;
	long parsed = strtol(argv[1], &end, 10);
	if (errno || end == argv[1] || *end || parsed < 1 ||
	    (unsigned long)parsed > SIZE_MAX / sizeof(double) ||
	    (kind != SIG_ANALYSIS_AUTOCORRELATION && parsed > LEGACY_MAX_WIDTH))
	    bu_exit(1, "%s: invalid window size: %s\n", progname, argv[1]);
	width = (size_t)parsed;
    }
    if (setmode(fileno(stdin), O_BINARY) == -1 || setmode(fileno(stdout), O_BINARY) == -1)
	bu_exit(1, "%s: cannot set binary stream mode\n", progname);
    samples = (double *)bu_malloc(width * sizeof(*samples), "analysis samples");
    result = (double *)bu_malloc(width * sizeof(*result), "analysis results");

    while ((count = fread(samples, sizeof(*samples), width, stdin)) > 0) {
	size_t output_count = width;
	int status;
	memset(samples + count, 0, (width - count) * sizeof(*samples));
	switch (kind) {
	    case SIG_ANALYSIS_AUTOCORRELATION:
		status = cv_autocorrelation(result, width, samples, width, 1);
		break;
	    case SIG_ANALYSIS_CENTER_CLIPPED:
		center_clip(samples, width);
		status = cv_autocorrelation(result, width, samples, width, 0);
		break;
	    case SIG_ANALYSIS_AMDF:
		status = cv_absolute_difference(result, width, samples, width);
		for (size_t lag = 0; lag < width; lag++)
		    result[lag] = AMDF_OFFSET - result[lag];
		break;
	    case SIG_ANALYSIS_PEAK: {
		size_t peak;
		status = cv_highest_peak(&peak, samples, width, FIRST_PEAK);
		result[0] = status == 0 ? (double)peak : -1.0;
		output_count = 1;
		break;
	    }
	    default: status = -1; break;
	}
	if (status < 0)
	    bu_exit(1, "%s: analysis failed\n", progname);
	if (fwrite(result, sizeof(*result), output_count, stdout) != output_count)
	    bu_exit(1, "%s: error writing stdout\n", progname);
    }
    if (ferror(stdin) || fflush(stdout) == EOF)
	bu_exit(1, "%s: stream I/O error\n", progname);

    bu_free(samples, "analysis samples");
    bu_free(result, "analysis results");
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
