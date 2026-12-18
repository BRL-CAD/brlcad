/*                          B W - D . C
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
/** @file bw-d.c
 *
 * Convert unsigned bytes to doubles.
 *
 *	% bw-d [-n || scale]
 *
 *	-n will normalize the data (scale 0 to 255, between 0.0 and 1.0).
 *
 */

#include "common.h"

#include <stdlib.h>
#include <stdint.h>
#include "bio.h"

#include "bu/app.h"
#include "bu/cv.h"
#include "bu/exit.h"
#include "bu/snooze.h"
#include "bu/str.h"
#include "vmath.h"

enum { WIDEN_BYTE = CV_8, WIDEN_SIGNED = CV_16 | CV_SIGNED_MASK, WIDEN_UNSIGNED = CV_16 };

int
main(int argc, char **argv)
{
    enum { BUFFER_SAMPLES = 512 };
    const int input_type = SIG_WIDEN_TYPE;
    const int channels = 1;
    const int source_cookie = CV_HOST_MASK | input_type | channels;
    const int output_cookie = CV_HOST_MASK | CV_D | channels;
    const size_t sample_size = bu_cv_itemlen(source_cookie);
    union {
	uint8_t bytes[BUFFER_SAMPLES];
	int16_t shorts[BUFFER_SAMPLES];
	uint16_t ushorts[BUFFER_SAMPLES];
    } buffer;
    double output[BUFFER_SAMPLES];
    double scale = 1.0;
    size_t count;
    const char *progname;

    bu_setprogname(argv[0]);
    progname = bu_getprogname();
    fprintf(stderr, "DEPRECATION WARNING:  This command is scheduled for removal.  Please contact the developers if you use this command.\n\n");
    bu_snooze(BU_SEC2USEC(1));

    if (argc == 2) {
	if (BU_STR_EQUAL(argv[1], "-n")) {
	    const double normal = input_type == WIDEN_BYTE ? UINT8_MAX :
		input_type == WIDEN_SIGNED ? -(double)INT16_MIN : (double)UINT16_MAX + 1.0;
	    scale = 1.0 / normal;
	} else {
	    scale = atof(argv[1]);
	}
    }
    if (argc > 2 || ZERO(scale) || isatty(fileno(stdin)))
	bu_exit(1, "Usage: %s [-n || scale] < samples > doubles\n", progname);
    if (setmode(fileno(stdin), O_BINARY) == -1 || setmode(fileno(stdout), O_BINARY) == -1)
	bu_exit(1, "%s: cannot set binary stream mode\n", progname);

    while ((count = fread(&buffer, sample_size, BUFFER_SAMPLES, stdin)) > 0) {
	if (bu_cv_w_cookie(output, output_cookie, sizeof(output), &buffer, source_cookie, count) != count)
	    bu_exit(1, "%s: numeric conversion failed\n", progname);
	if (!EQUAL(scale, 1.0)) {
	    for (size_t index = 0; index < count; index++)
		output[index] *= scale;
	}
	if (fwrite(output, sizeof(*output), count, stdout) != count)
	    bu_exit(1, "%s: error writing stdout\n", progname);
    }
    if (ferror(stdin) || fflush(stdout) == EOF)
	bu_exit(1, "%s: stream I/O error\n", progname);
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
