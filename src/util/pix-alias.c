/*                     P I X - A L I A S . C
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
/** @file util/pix-alias.c
 *
 * Convert BRL PIX format image files to ALIAS(tm) PIX format files.
 *
 * Format of a BRL PIX file:
 * RGB RGB RGB RGB .... RGB
 * --------------------------------------------------
 * Format of an ALIAS(tm) PIX file:
 * 16bit-x-dimension
 * 16bit-y-dimension
 * 16bit-x-offset (usually 0)
 * 16bit-y-offset (usually y-1)
 * 16bit-depth-count (a 16 bit int containing the number of bits per pixel)
 * run-length encoded pixel data.  Each entry of the form:
 * 1byte run length, B, G, R
 *
 * Run length of 0 seems to be meaningless.
 */

#include "common.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "bio.h"

#include "bu/app.h"
#include "bu/getopt.h"
#include "bu/opt.h"
#include "bu/malloc.h"
#include "bu/exit.h"


/* declarations to support use of bu_getopt() system call */
char options[] = "s:w:n:h?";
char optflags[sizeof(options)];
char noname[] = "(noname)";
char *progname = noname;

int x=512;
int y=512;

struct aliashead {
    short x, y;		/* dimensions of this image in X and Y */
    short xoff, yoff;	/* offsets of pixels */
    short bitplanes;	/* the number of bits per pixel */
};

/*
 * Main function of program
 */
void
doit(void)
{
    struct aliashead ah;
    char *image;
    size_t bufsize, idx, cpix;
    unsigned cnt;
    int n;

    if ((size_t)x > SIZE_MAX / 3 / (size_t)y) {
	(void) fprintf(stderr, "Error: image dimensions are too large\n");
	bu_exit(-2, NULL);
    }
    bufsize = (size_t)x * (size_t)y * 3;

    /* allocate a buffer for the image */
    if ((image = (char *)bu_calloc(bufsize, 1, "image")) == (char *)NULL) {
	(void) fprintf(stderr, "Error: Insufficient memory for image buffer\n");
	bu_exit (-2, NULL);
    }
    /* read in the image (reverse the order of the scanlines) */
    for (n=y-1; n >= 0; --n)
	if (fread(&image[n*x*3], x*3, 1, stdin) != 1) {
	    (void) fprintf(stderr, "Error reading image at scanline %d\n", n);
	    bu_free(image, "image alloc from malloc");
	    bu_exit (-2, NULL);
	}

    /* create & write the alias pix file header */
    ah.x = x;
    ah.y = y;
    ah.xoff = 0;
    ah.yoff = y - 1;
    ah.bitplanes = 24;

    /* the weird output style is to circumvent differences in
     * machine architectures
     */

    (void) putchar((x & 0x0ff00) >> 8);
    (void) putchar((x & 0x0ff));
    (void) putchar((y & 0x0ff00) >> 8);
    (void) putchar((y & 0x0ff));
    (void) putchar(0);
    (void) putchar(0);
    (void) putchar((ah.yoff & 0x0ff00) >> 8);
    (void) putchar((ah.yoff & 0x0ff));
    (void) putchar(0);
    (void) putchar(24);

    for (idx=0; idx < bufsize;) {
	cpix = idx; cnt=0;
	while (cnt < 0x0ff && idx < bufsize-2 &&
	       image[idx] == image[cpix] &&
	       image[idx+1] == image[cpix+1] &&
	       image[idx+2] == image[cpix+2]) {

	    idx += 3; ++cnt;
	}
	/* Alias files are count, B, G, R */
	(void) putchar((char) cnt);
	(void) putchar(image[cpix+2]);
	(void) putchar(image[cpix+1]);
	(void) putchar(image[cpix]);
    }
    if (ferror(stdout) || fflush(stdout) == EOF) {
	perror("pix-alias write");
	bu_free(image, "image alloc from malloc");
	bu_exit(-2, NULL);
    }
    bu_free(image, "image alloc from malloc");
}


void usage(void)
{
    fprintf(stderr, "Usage: %s [ -s squaresize ] [-w file_width ] [-n file_height ]\n", progname);
    fprintf(stderr, "\t< BRLpixfile > ALIASpixfile\n");
    bu_exit (1, NULL);
}


int
main(int ac, char **av)
{
    int c;
    size_t optlen;

    bu_setprogname(av[0]);
    progname = *av;
    if (isatty(fileno(stdin))) usage();

    setmode(fileno(stdin), O_BINARY);
    setmode(fileno(stdout), O_BINARY);

    /* Get # of options & turn all the option flags off
     */
    optlen = strlen(options);

    for (size_t i = 0; i < optlen; optflags[i++] = '\0');

    /* Turn off bu_getopt's error messages */
    bu_opterr = 0;

    /* get all the option flags from the command line
     */
    while ((c=bu_getopt(ac, av, options)) != -1)
	switch (c) {
	    case 'w' :
		if (!bu_opt_scan_int_range(bu_optarg, &x, 1, USHRT_MAX, "input width"))
		    usage();
		break;
	    case 'n' :
		if (!bu_opt_scan_int_range(bu_optarg, &y, 1, USHRT_MAX, "input height"))
		    usage();
		break;
	    case 's' :
		if (!bu_opt_scan_int_range(bu_optarg, &x, 1, USHRT_MAX, "input size"))
		    usage();
		y = x;
		break;
	    default	: usage(); break;
	}

    if (bu_optind < ac) {
	usage();
    }
    doit();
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
