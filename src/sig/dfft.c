/*                          D F F T . C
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
/** @file dfft.c
 *
 * Compute FFT's of a stream of doubles (Real data).
 *
 * Presently 512 point spectrum only, which means we need a 1K data
 * segment to get spectrum at midpoint.
 *
 */

#include "common.h"

#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "bio.h"

#include "bu/app.h"
#include "bu/getopt.h"
#include "bu/exit.h"
#include "cv.h"
#include "vmath.h"

enum { FFT_WIDTH = 1024, OUTPUT_BINS = FFT_WIDTH / 2, BAND_RADIUS = 9, BAND_TAPS = 2 * BAND_RADIUS + 1 };

struct display_options {
    double min_db;
    int log_frequency;
    int critical_band;
    int linear;
    int ascii;
    int normalize;
    int phase;
    double weights[BAND_TAPS];
    double weight_sum;
};

void cbweights(double *filter, int window, int points);
void sig_log_spectrum(const double *input, double *output, int count);

static void
magnitude_display(double *mags, const struct cv_spectrum_bin *bins, const struct display_options *options)
{
    const double min_power = 1.0e-18;
    const double silent_db = -180.0;

    for (size_t bin = 0; bin < OUTPUT_BINS; bin++) {
	double real = bins[bin].real / FFT_WIDTH;
	double imag = bins[bin].imag / FFT_WIDTH;
	double power = real * real + imag * imag;
	mags[bin] = options->linear ? power : power > min_power ? 10.0 * log10(power) : silent_db;
    }
    if (options->log_frequency) {
	double mapped[OUTPUT_BINS];
	sig_log_spectrum(mags, mapped, OUTPUT_BINS);
	memcpy(mags, mapped, sizeof(mapped));
    }
    if (options->critical_band) {
	double original[OUTPUT_BINS];
	memcpy(original, mags, sizeof(original));
	for (size_t bin = BAND_RADIUS; bin < OUTPUT_BINS - BAND_RADIUS; bin++) {
	    double sum = 0.0;
	    for (size_t tap = 0; tap < BAND_TAPS; tap++)
		sum += original[bin - BAND_RADIUS + tap] * options->weights[tap];
	    mags[bin] = sum / options->weight_sum;
	}
    }
    if (options->normalize) {
	double max = mags[1];
	for (size_t bin = 2; bin < OUTPUT_BINS; bin++) {
	    if (mags[bin] > max)
		max = mags[bin];
	}
	if (options->linear) {
	    if (fabs(max) > 0.0) {
		for (size_t bin = 0; bin < OUTPUT_BINS; bin++)
		    mags[bin] /= max;
	    }
	} else {
	    for (size_t bin = 0; bin < OUTPUT_BINS; bin++)
		mags[bin] = fmax(options->min_db, mags[bin] - max);
	}
    }
}

int
main(int argc, char **argv)
{
    static const char usage[] =
	"Usage: dfft [options] [ignored_width] < doubles > 512logmags\n"
	"\n"
	"Options:\n"
	"  -d dB  minimum dB (default 120)\n"
	"  -l     log frequency scale\n"
	"  -c     critical band filter (3rd octave)\n"
	"  -p     phase\n"
	"  -N     normalized PSD to max magnitude\n"
	"  -L     linear output (no dB mag)\n"
	"  -A     ascii output (magnitude only)\n";
    const double default_min_db = -120.0;
    struct display_options options = {0};
    double samples[FFT_WIDTH];
    struct cv_spectrum_bin bins[OUTPUT_BINS + 1];
    double output[OUTPUT_BINS];
    int option;
    size_t count;

    options.min_db = default_min_db;
    bu_setprogname(argv[0]);
    while ((option = bu_getopt(argc, argv, "d:clpLANh?")) != -1) {
	switch (option) {
	    case 'd': options.min_db = -atof(bu_optarg); break;
	    case 'c': options.critical_band = 1; break;
	    case 'l': options.log_frequency = 1; break;
	    case 'p': options.phase = 1; break;
	    case 'L': options.linear = 1; break;
	    case 'A': options.ascii = 1; break;
	    case 'N': options.normalize = 1; break;
	    default: bu_exit(1, "%s", usage);
	}
    }
    if (isatty(fileno(stdin)) || isatty(fileno(stdout)))
	bu_exit(1, "%s", usage);
    if (setmode(fileno(stdin), O_BINARY) == -1 ||
	((options.phase || !options.ascii) && setmode(fileno(stdout), O_BINARY) == -1))
	bu_exit(1, "dfft: cannot set binary stream mode\n");

    if (options.critical_band) {
	cbweights(options.weights, FFT_WIDTH, BAND_TAPS);
	for (size_t tap = 0; tap < BAND_TAPS; tap++)
	    options.weight_sum += options.weights[tap];
    }
    while ((count = fread(samples, sizeof(*samples), FFT_WIDTH, stdin)) > 0) {
	if (count < FFT_WIDTH) {
	    fprintf(stderr, "dfft: warning - partial record, adding %zu zeros\n", FFT_WIDTH - count);
	    memset(samples + count, 0, (FFT_WIDTH - count) * sizeof(*samples));
	}
	if (cv_spectrum(bins, OUTPUT_BINS + 1, samples, FFT_WIDTH))
	    bu_exit(1, "dfft: cannot compute spectrum\n");
	if (options.phase) {
	    output[0] = 0.0;
	    for (size_t bin = 1; bin < OUTPUT_BINS; bin++)
		output[bin] = atan2(bins[bin].imag, bins[bin].real) * M_1_PI;
	} else {
	    magnitude_display(output, bins, &options);
	}
	if (options.ascii && !options.phase) {
	    for (size_t bin = 0; bin < OUTPUT_BINS; bin++) {
		if (printf("%g %g\n", (double)bin / FFT_WIDTH, output[bin]) < 0)
		    bu_exit(1, "dfft: error writing stdout\n");
	    }
	} else if (fwrite(output, sizeof(*output), OUTPUT_BINS, stdout) != OUTPUT_BINS) {
	    bu_exit(1, "dfft: error writing stdout\n");
	}
    }
    if (ferror(stdin) || fflush(stdout) == EOF)
	bu_exit(1, "dfft: stream I/O error\n");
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
