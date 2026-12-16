/*                      P I X E M B E D . C
 * BRL-CAD
 *
 * Copyright (c) 1992-2026 United States Government as represented by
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
/** @file util/pixembed.c
 *
 * Embed a smaller pix file in a larger space, replicating the boundary
 * pixels to fill out the borders, and output as a pix file.
 *
 */

#include "common.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include "bio.h"

#include "bu/app.h"
#include "bu/getopt.h"
#include "bu/opt.h"
#include "bu/malloc.h"
#include "bu/exit.h"


unsigned char *obuf;

size_t scanlen;		/* length of infile (and buffer) scanlines */

FILE *buffp;
static char *file_name;

size_t xin = 512;
size_t yin = 512;
size_t xout = 512;
size_t yout = 512;

size_t border_inset = 0;	/* Sometimes border pixels are bad */

size_t inbase;

void load_buffer(void), write_buffer(void);

static char usage[] = "\
Usage: pixembed [-b border_inset] \n\
	[-s squareinsize] [-w inwidth] [-n inheight]\n\
	[-S squareoutsize] [-W outwidth] [-N outheight] [in.pix] > out.pix\n";

char hyphen[] = "-";

int
get_args(int argc, char **argv)
{
    int c;

    while ((c = bu_getopt(argc, argv, "b:s:w:n:S:W:N:h?")) != -1) {
	switch (c) {
	    case 'b':
		if (!bu_opt_scan_size_t_range(bu_optarg, &border_inset, 0, SIZE_MAX, "border inset"))
		    return 0;
		break;
	    case 'S':
		/* square size */
		if (!bu_opt_scan_size_t_range(bu_optarg, &xout, 1, SIZE_MAX, "output size"))
		    return 0;
		yout = xout;
		break;
	    case 's':
		/* square size */
		if (!bu_opt_scan_size_t_range(bu_optarg, &xin, 1, SIZE_MAX, "input size"))
		    return 0;
		yin = xin;
		break;
	    case 'W':
		if (!bu_opt_scan_size_t_range(bu_optarg, &xout, 1, SIZE_MAX, "output width"))
		    return 0;
		break;
	    case 'w':
		if (!bu_opt_scan_size_t_range(bu_optarg, &xin, 1, SIZE_MAX, "input width"))
		    return 0;
		break;
	    case 'N':
		if (!bu_opt_scan_size_t_range(bu_optarg, &yout, 1, SIZE_MAX, "output height"))
		    return 0;
		break;
	    case 'n':
		if (!bu_opt_scan_size_t_range(bu_optarg, &yin, 1, SIZE_MAX, "input height"))
		    return 0;
		break;

	    default:		/* 'h' '?' */
		return 0;
	}
    }

    if (bu_optind >= argc) {
	if (isatty(fileno(stdin)))
	    return 0;
	file_name = hyphen;
	buffp = stdin;
    } else {
	file_name = argv[bu_optind];
	bu_optind++;
	if (argc > bu_optind) {
	    fprintf(stderr, "pixembed: excess argument(s) not supported\n");
	    return 0;
	}
	if ((buffp = fopen(file_name, "rb")) == NULL) {
	    fprintf(stderr,
		    "pixembed: cannot open \"%s\" for reading\n",
		    file_name);
	    return 0;
	}
    }

    if (argc > bu_optind) {
	fprintf(stderr, "pixembed: excess argument(s) not supported\n");
	return 0;
    }

    return 1;		/* OK */
}


int
main(int argc, char **argv)
{
    size_t bottom_margin;
    size_t interior_rows;
    size_t top_margin;
    size_t i;
    size_t y;

    bu_setprogname(argv[0]);

    setmode(fileno(stdin), O_BINARY);
    setmode(fileno(stdout), O_BINARY);

    if (!get_args(argc, argv) || isatty(fileno(stdout))) {
	(void)fputs(usage, stderr);
	bu_exit (1, NULL);
    }

    if (xout < xin || yout < yin) {
	fprintf(stderr, "pixembed: output size must be at least the input size\n");
	bu_exit (3, NULL);
    }

    if (border_inset > (xin - 1) / 2 || border_inset > (yin - 1) / 2) {
	fprintf(stderr, "pixembed: border inset must leave at least one input row and column\n");
	bu_exit (4, NULL);
    }

    inbase = (xout - xin) / 2;
    bottom_margin = (yout - yin) / 2;
    top_margin = yout - yin - bottom_margin;
    interior_rows = yin - 2 * border_inset;

    /* Allocate storage for one output line */
    scanlen = 3*xout;
    obuf = (unsigned char *)bu_malloc(scanlen, "obuf");

    /* Discard suspect border rows, then replicate the first usable row. */
    for (i = 0; i < border_inset; i++)
	load_buffer();
    load_buffer();

    for (y = 0; y < bottom_margin + border_inset + 1; y++)
	write_buffer();

    for (y = 1; y < interior_rows; y++) {
	load_buffer();
	write_buffer();
    }

    /* Replicate the last usable row through the discarded edge and margin. */
    for (y = 0; y < top_margin + border_inset; y++)
	write_buffer();

    bu_free(obuf, "obuf");

    return 0;
}


/*
 * Read one input scanline into the middle of the output scanline,
 * and duplicate the border pixels.
 */
void
load_buffer(void)
{
    size_t ret;
    unsigned char r, g, b;
    unsigned char *cp;
    size_t i;

    ret = fread(obuf + inbase*3, 3, xin, buffp);
    if (ret != xin) {
	perror("pixembed fread");
	bu_exit (7, NULL);
    }
    r = obuf[(inbase+border_inset)*3+0];
    g = obuf[(inbase+border_inset)*3+1];
    b = obuf[(inbase+border_inset)*3+2];

    cp = obuf;
    for (i=0; i<inbase+border_inset; i++) {
	*cp++ = r;
	*cp++ = g;
	*cp++ = b;
    }

    r = obuf[(xin+inbase-1-border_inset)*3+0];
    g = obuf[(xin+inbase-1-border_inset)*3+1];
    b = obuf[(xin+inbase-1-border_inset)*3+2];
    cp = &obuf[(xin+inbase+0-border_inset)*3+0];
    for (i=xin+inbase-border_inset; i<xout; i++) {
	*cp++ = r;
	*cp++ = g;
	*cp++ = b;
    }

}


/*
 * Write the buffer to stdout, with error checking.
 */
void
write_buffer(void)
{
    if (fwrite(obuf, 3, xout, stdout) != xout) {
	perror("pixembed stdout fwrite");
	bu_exit (8, NULL);
    }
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
