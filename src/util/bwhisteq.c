/*                      B W H I S T E Q . C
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
/** @file util/bwhisteq.c
 *
 * Build up the histogram of a picture and output the "equalized"
 * version of it on stdout.
 *
 */

#include "common.h"

#include <stdlib.h>
#include <ctype.h>
#include <string.h>

#include "bio.h"

#include "bu/app.h"
#include "bu/file.h"
#include "bu/str.h"
#include "bu/exit.h"


int
main(int argc, char **argv)
{
    static const char usage[] = "Usage: bwhisteq [-v] file.bw > file.equalized\n";

    int verbose = 0;
    FILE *fp = NULL;

    double havg = 0.0;
    double hint = 0.0;
    int i = 0;
    size_t n = 0;
    long r = 0;
    unsigned char *bp = NULL;

#define BUFSIZE 512
    unsigned char buf[BUFSIZE] = {0};
    unsigned char obuf[BUFSIZE] = {0};

#define BINSIZE 256
    long bin[BINSIZE] = {0};
    unsigned char result[BINSIZE] = {0};
    int left[BINSIZE] = {0};
    int right[BINSIZE] = {0};

    bu_setprogname(argv[0]);
    setmode(fileno(stdout), O_BINARY);

    if (argc > 1 && BU_STR_EQUAL(argv[1], "-v")) {
	verbose++;
	argc--;
	argv++;
    }

    if (argc != 2 || isatty(fileno(stdout))) {
	bu_exit(1, "%s", usage);
    }

    if ((fp = fopen(argv[1], "rb")) == NULL) {
	bu_exit(2, "bwhisteq: Can't open \"%s\"\n", argv[1]);
    }

    /* Tally up the intensities */
    havg = 0.0;
    while ((n = fread(buf, sizeof(*buf), BUFSIZE, fp)) > 0) {
	bp = &buf[0];
	for (size_t j = 0; j < n; j++)
	    bin[ *bp++ ]++;
	havg += n;
    }
    if (ferror(fp))
	bu_exit(1, "bwhisteq: error reading input\n");
    havg /= (double)BINSIZE;

    r = 0;
    hint = 0;
    for (i = 0; i < BINSIZE; i++) {
	left[i] = r;
	hint += bin[i];
	while (hint > havg) {
	    hint -= havg;
	    r++;
	}
	right[i] = r;
	result[i] = (left[i] + right[i]) / 2;
    }

    if (verbose) {
	for (i = 0; i < BINSIZE; i++)
	    fprintf(stderr, "result[%d] = %d\n", i, result[i]);
    }

    if (bu_fseek(fp, 0, SEEK_SET) != 0)
	bu_exit(1, "bwhisteq: error rewinding input\n");
    while ((n = fread(buf, 1, BUFSIZE, fp)) > 0) {
	for (size_t j = 0; j < n; j++) {
	    long idx = buf[j];

	    if (idx < 0)
		idx = 0;
	    if (idx > BINSIZE-1)
		idx = BINSIZE-1;

	    if (left[idx] == right[idx])
		obuf[j] = left[idx];
	    else {
		obuf[j] = result[idx];
	    }
	}
	if (fwrite(obuf, 1, n, stdout) != n)
	    bu_exit(1, "bwhisteq: error writing output\n");
    }
    if (ferror(fp))
	bu_exit(1, "bwhisteq: error rereading input\n");
    if (fclose(fp) == EOF)
	bu_exit(1, "bwhisteq: error closing input\n");
    if (ferror(stdout) || fflush(stdout) == EOF)
	bu_exit(1, "bwhisteq: error writing output\n");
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
