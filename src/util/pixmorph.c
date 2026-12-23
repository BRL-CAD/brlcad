/*                      P I X M O R P H . C
 * BRL-CAD
 *
 * Copyright (c) 1996-2026 United States Government as represented by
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
/** @file util/pixmorph.c
 *
 * Utility for morphing two BRL-CAD pix files.
 *
 * Morphs two pix files.  Performs the morph according to the given
 * line segment correspondence file and two values in [0, 1]: the
 * first, warpfrac, is a value which describes how far each image is
 * warped; the second, dissolvefrac, specifies how much of a
 * cross-dissolve is performed on the two resulting warped images to
 * produce an output.  Typically, the user sets warpfrac =
 * dissolvefrac.  See the man page for more details.
 *
 * For details of the morph algorithm, see
 *    T. Beier and S. Neely.  Feature-Based Image Metamorphosis.  In
 *    "SIGGRAPH 1992 Computer Graphics Proceedings (volume 26 number 2)"
 *    (Chicago, July 26-31, 1992).
 */

#include "common.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <math.h>

#include "bio.h"

#include "vmath.h"
#include "bu/arg.h"
#include "bu/app.h"
#include "bu/color.h"
#include "bu/exit.h"
#include "bu/log.h"
#include "bu/malloc.h"
#include "bn.h"
#include "dm.h"


/* Adapted from an assignment for
 * 15-463 Advanced Computer Graphics
 * Professor Paul Heckbert
 * Carnegie Mellon University
 */

/* CBLEND is for interpolating characters.  Useful for dissolve. */
#define CBLEND(a, b, cfrac) (unsigned char)(((256-cfrac)*(int)(a)+\
					     cfrac*(int)(b))>>8)

/* DBLEND is for interpolating doubles.  Useful for warping. */
#define DBLEND(a, b, dfrac) ((1.0-dfrac)*(double)(a)+dfrac*(double)(b))

#define FIRST 0
#define MIDDLE 1
#define LAST 2

#define EPSILON 10e-8

/* Hopefully the distance between two pixels in the image will be less
   than the following value.  If not, cap it at this value in the
   computations.*/
#define MAXLEN 65536

/* gprof tells me that 73% of the time to execute was spent in those two
   pow() function calls.  So, we "memorize" a little bit, and don't call those
   pow()s for weights already calculated (they only depend on length and dist,
   which range from 0 to MAXLEN.) Truncating them to integers changes things
   *very* little...trust me. */
double weightlookup[MAXLEN];

struct pixmorph_args {
    struct pixmorph_args *self;
    int help;
    long autosize;
    size_t width;
    size_t height;
};

enum pixmorph_dimension {
    PIXMORPH_WIDTH,
    PIXMORPH_HEIGHT
};


static int
pixmorph_dimension(struct bu_vls *msg, const char *arg, void *storage,
	enum pixmorph_dimension dimension)
{
    struct pixmorph_args *args = storage ? *(struct pixmorph_args **)storage : NULL;
    size_t value;

    if (!bu_arg_size_t_range_from_str(msg, &value, arg, 10, 1, SIZE_MAX))
	return -1;
    if (args) {
	if (dimension == PIXMORPH_WIDTH)
	    args->width = value;
	else
	    args->height = value;
	args->autosize = 0;
    }
    return 0;
}


static int
pixmorph_width(struct bu_vls *msg, const char *arg, void *storage)
{
    return pixmorph_dimension(msg, arg, storage, PIXMORPH_WIDTH);
}


static int
pixmorph_height(struct bu_vls *msg, const char *arg, void *storage)
{
    return pixmorph_dimension(msg, arg, storage, PIXMORPH_HEIGHT);
}


static const struct bu_arg_option pixmorph_options[] = {
    BU_ARG_FLAG("h", "help", struct pixmorph_args, help,
	"Print help and exit"),
    BU_ARG_ALIAS("?", NULL, "help", 1),
    BU_ARG_CUSTOM("w", "width", struct pixmorph_args, self,
	pixmorph_width, "pixels", "Set the input image width"),
    BU_ARG_CUSTOM("n", "height", struct pixmorph_args, self,
	pixmorph_height, "pixels", "Set the input image height"),
    BU_ARG_OPTION_NULL
};

static const struct bu_arg_operand pixmorph_operands[] = {
    BU_ARG_OPERAND("first-image", BU_ARG_VALUE_FILE, 1, 1,
	"First PIX input image", NULL),
    BU_ARG_OPERAND("second-image", BU_ARG_VALUE_FILE, 1, 1,
	"Second PIX input image", NULL),
    BU_ARG_OPERAND("lines-file", BU_ARG_VALUE_FILE, 1, 1,
	"Feature correspondence file", NULL),
    BU_ARG_OPERAND_NUMBER_RANGE("warp-fraction", 1, 1, 1, 0.0, 1, 1.0,
	"Feature warp fraction", NULL),
    BU_ARG_OPERAND_NUMBER_RANGE("dissolve-fraction", 1, 1, 1, 0.0, 1, 1.0,
	"Cross-dissolve fraction", NULL),
    BU_ARG_OPERAND_NULL
};

static const struct bu_arg_schema pixmorph_schema = BU_ARG_SCHEMA(
    "pixmorph", "Morph between two PIX images",
    pixmorph_options, pixmorph_operands, BU_ARG_PARSE_OPTIONS_FIRST,
    BU_ARG_SCHEMA_META_HELP(NULL, NULL, NULL, NULL, NULL));

static const struct bu_arg_grammar pixmorph_grammar = {
    &pixmorph_schema, NULL, NULL
};

/* Basically, we throw *everything* that doesn't need to be recalculated
 * into this structure.  Makes things go faster later.
 * "oo" means "one over" -- floating point divides are much more expensive
 * than multiplies
 */

struct ldata {
    double x_1, y_1, x_2, y_2;
    double xdelta, ydelta;
    double oolensq, oolen, len;
    double len_pb;
};


struct lineseg {
    struct ldata s[3];
};


/*
 * cross_dissolve
 *
 * Takes the two given images "wa" and "wb", and cross-dissolves them by
 * "dissolvefrac", placing the resulting image in "morph".
 */

void
cross_dissolve(unsigned char *morph, unsigned char *wa, unsigned char *wb, int dissolvefrac, long int numpixels)
{
    int i;

    for (i = 0; i < numpixels; i++, morph += 3, wa += 3, wb += 3) {
	morph[RED] = CBLEND(wa[RED], wb[RED], dissolvefrac);
	morph[GRN] = CBLEND(wa[GRN], wb[GRN], dissolvefrac);
	morph[BLU] = CBLEND(wa[BLU], wb[BLU], dissolvefrac);
    }
}


/*
 * warp_image
 *
 * Takes the src image (which is either "FIRST" or "LAST", depending on the
 * value in "which"), and warps it in the appropriate manner (with bilinear
 * interpolation to avoid blockiness).
 */

void
warp_image(unsigned char *dest, unsigned char *src,
	   struct lineseg *lines, int which,
	   long int width, long int height,
	   long int numlines,
	   double a, double b)
{
    long int i, j, k, width3;
    struct lineseg *tlines;

    width3 = width*3;
    for (i = 0; i < height; i++) {
	fprintf(stderr, "line %ld   \r", height-i);
	fflush(stderr);
	for (j = 0; j < width; j++, dest += 3) {
	    double dsum_x, dsum_y, weightsum, x_x, x_y, new_x, new_y,
		frac_x, frac_y, newcolor;
	    int fin_x, fin_y, findex;

	    x_x = (double)j;
	    x_y = (double)i;

	    weightsum = dsum_x = dsum_y = 0.0;
	    for (k = 0, tlines = lines; k < numlines; k++, tlines++) {
		double x_minus_p_x, x_minus_p_y, u, v, x, y, weight,
		    dist, tmpx, tmpy;
		long int l2;

		/* This is a fairly straightforward implementation of the
		   algorithm in Beier and Neely's paper.
		   We work only with vector components here... note that
		   Perpendicular((a, b)) = (b, -a). */

		x_minus_p_x = x_x - tlines->s[MIDDLE].x_1;
		x_minus_p_y = x_y - tlines->s[MIDDLE].y_1;

		u = x_minus_p_x * tlines->s[MIDDLE].xdelta +
		    x_minus_p_y * tlines->s[MIDDLE].ydelta;
		u *= tlines->s[MIDDLE].oolensq;

		v = x_minus_p_x * tlines->s[MIDDLE].ydelta -
		    x_minus_p_y * tlines->s[MIDDLE].xdelta;
		v *= tlines->s[MIDDLE].oolen;

		if (u < 0) {
		    tmpx = tlines->s[MIDDLE].x_1 - x_x;
		    tmpy = tlines->s[MIDDLE].y_1 - x_y;
		    dist = sqrt(tmpx*tmpx+tmpy*tmpy);
		} else if (u > 1) {
		    tmpx = tlines->s[MIDDLE].x_2 - x_x;
		    tmpy = tlines->s[MIDDLE].y_2 - x_y;
		    dist = sqrt(tmpx*tmpx+tmpy*tmpy);
		} else
		    dist = fabs(v);

		l2 = (long int)dist;
		if (l2 > MAXLEN-1) l2 = MAXLEN-1;

		if (weightlookup[l2] > -0.5)
		    weight = weightlookup[l2];
		else
		    weight = weightlookup[l2] = pow(1.0 / (a + dist), b);

		weight *= tlines->s[MIDDLE].len_pb;

		x = tlines->s[which].x_1 + u*tlines->s[which].xdelta +
		    v*tlines->s[which].oolen*tlines->s[which].ydelta - x_x;
		y = tlines->s[which].y_1 + u*tlines->s[which].ydelta -
		    v*tlines->s[which].oolen*tlines->s[which].xdelta - x_y;

		dsum_x += x * weight;
		dsum_y += y * weight;
		weightsum += weight;
	    }

	    if (weightsum < EPSILON) {
		new_x = x_x;
		new_y = x_y;
	    } else {
		new_x = x_x + dsum_x / weightsum;
		new_y = x_y + dsum_y / weightsum;
	    }

	    if (new_x < 0.0) new_x = 0.0;
	    if (new_x > (double)width-1.01) new_x = (double)width-1.01;
	    if (new_y < 0.0) new_y = 0.0;
	    if (new_y > (double)height-1.01) new_y = (double)height-1.01;

	    fin_x = (int)(new_x+.5);
	    fin_y = (int)(new_y+.5);

	    /* The following should be unnecessary... */

	    if (fin_x < 0) fin_x = 0;
	    if (fin_y < 0) fin_y = 0;
	    if (fin_x > width-2) fin_x = width-2;
	    if (fin_y > height-2) fin_y = height-2;

	    /* End of unnecessary stuff. */

	    findex = 3*(fin_x + fin_y*width);

	    frac_x = new_x - (double)fin_x;
	    frac_y = new_y - (double)fin_y;

#define ICLAMP(d, a, b) (d < a ? (int)a : d > b ? (int)b : (int)d)

	    /* Bilinear interpolation.
	       It's somewhat more expensive than it needs to be.
	       I'm going for clarity, here. */

	    newcolor = ((1-frac_x)*(1-frac_y)*(double)src[findex+RED] +
			(1-frac_y)*frac_x*(double)src[findex+3+RED] +
			frac_y*frac_x*(double)src[findex+width3+3+RED] +
			frac_y*(1-frac_x)*(double)src[findex+width3+RED]);
	    dest[RED] = ICLAMP(newcolor, 0, 255);

	    newcolor = ((1-frac_x)*(1-frac_y)*(double)src[findex+GRN] +
			(1-frac_y)*frac_x*(double)src[findex+3+GRN] +
			frac_y*frac_x*(double)src[findex+width3+3+GRN] +
			frac_y*(1-frac_x)*(double)src[findex+width3+GRN]);
	    dest[GRN] = ICLAMP(newcolor, 0, 255);

	    newcolor = ((1-frac_x)*(1-frac_y)*(double)src[findex+BLU] +
			(1-frac_y)*frac_x*(double)src[findex+3+BLU] +
			frac_y*frac_x*(double)src[findex+width3+3+BLU] +
			frac_y*(1-frac_x)*(double)src[findex+width3+BLU]);
	    dest[BLU] = ICLAMP(newcolor, 0, 255);
	}
    }
}


/*
 * lines_read
 *
 * Fills up the lines array given by "lines" with the "numlines" many
 * line segment pairs from the given file.  Since the lines are in unit
 * square space, we multiply and stuff to get them to our space.
 * Furthermore, we calculate all of the useful information, including
 * interpolation, length, etc...
 */


int
lines_read(FILE *fp, long int numlines,
	   struct lineseg *lines,
	   long int width, long int height,
	   double warpfrac, double pb)
{
    long int i, j;
    double x_1, y_1, x_2, y_2, x_3, y_3, x_4, y_4;

    for (i = 0; i < numlines; i++, lines++) {
	if (fscanf(fp, "%lf %lf %lf %lf %lf %lf %lf %lf ",
		   &x_1, &y_1, &x_2, &y_2, &x_3, &y_3, &x_4, &y_4) < 4) {
	    bu_exit(1, "pixmorph: lines_read: failure\n");
	}

	if ((fabs(x_1-x_2) < EPSILON && fabs(y_1-y_2) < EPSILON) ||
	    (fabs(x_3-x_4) < EPSILON && fabs(y_3-y_4) < EPSILON)) {
	    fprintf(stderr, "pixmorph: warning: zero-length line segment\n");
	    --numlines;
	    continue;
	}

	lines->s[FIRST].x_1 = (double)width*x_1;
	lines->s[FIRST].y_1 = (double)height*y_1;
	lines->s[FIRST].x_2 = (double)width*x_2;
	lines->s[FIRST].y_2 = (double)height*y_2;
	lines->s[LAST].x_1 = (double)width*x_3;
	lines->s[LAST].y_1 = (double)height*y_3;
	lines->s[LAST].x_2 = (double)width*x_4;
	lines->s[LAST].y_2 = (double)height*y_4;

	/* Now, the other useful information. */

	lines->s[MIDDLE].x_1 = DBLEND(lines->s[FIRST].x_1,
				      lines->s[LAST].x_1, warpfrac);
	lines->s[MIDDLE].y_1 = DBLEND(lines->s[FIRST].y_1,
				      lines->s[LAST].y_1, warpfrac);
	lines->s[MIDDLE].x_2 = DBLEND(lines->s[FIRST].x_2,
				      lines->s[LAST].x_2, warpfrac);
	lines->s[MIDDLE].y_2 = DBLEND(lines->s[FIRST].y_2,
				      lines->s[LAST].y_2, warpfrac);

	for (j = 0; j < 3; j++) {
	    lines->s[j].xdelta = lines->s[j].x_2 - lines->s[j].x_1;
	    lines->s[j].ydelta = lines->s[j].y_2 - lines->s[j].y_1;
	    lines->s[j].oolensq = 1.0/(lines->s[j].xdelta*lines->s[j].xdelta +
				       lines->s[j].ydelta*lines->s[j].ydelta);
	    lines->s[j].oolen = sqrt(lines->s[j].oolensq);
	    lines->s[j].len = 1.0/lines->s[j].oolen;
	    lines->s[j].len_pb = pow(lines->s[j].len, pb);
	}
    }

    return numlines;
}


/*
 * lines_headerinfo
 *
 * Gets the useful header information from the given lines file.
 */

void
lines_headerinfo(FILE *fp, double *ap, double *bp, double *pp, long int *np)
{
    if (fscanf(fp, "%lf %lf %lf %ld ", ap, bp, pp, np) < 4) {
	bu_exit(1, "pixmorph: cannot read header info in lines file\n");
    }
}

size_t
pix_readpixels(FILE *fp, size_t numpix, unsigned char *pixarray)
{
    return fread(pixarray, 3, numpix, fp);
}


int
pix_writepixels(size_t numpix, unsigned char *pixarray)
{
    return fwrite(pixarray, 3, numpix, stdout);
}


int
main(int argc, char **argv)
{
    const char *picAname, *picBname, *linesfilename;
    FILE *picA, *picB, *linesfile;
    size_t pixel_count;
    int dissolvefrac;
    double warpfrac;
    double dissolve;
    unsigned char *pa, *pb, *wa, *wb, *morph;
    double a, b, p;
    long int numlines;
    long int image_width, image_height;
    struct lineseg *lines;
    long int i;
    struct pixmorph_args args = {NULL, 0, 1L, 0, 0};
    struct bu_vls msg = BU_VLS_INIT_ZERO;
    args.self = &args;

    bu_setprogname(argv[0]);

    int introspection = bu_arg_introspect(&msg, &pixmorph_grammar, argc - 1,
	(const char * const *)(argv + 1));
    if (introspection != 0) {
	bu_flog(introspection > 0 ? stdout : stderr, "%s", bu_vls_cstr(&msg));
	bu_vls_free(&msg);
	return introspection > 0 ? 0 : 1;
    }
    int operand_index = bu_arg_schema_parse_complete(&pixmorph_schema, &args,
	&msg, argc - 1, (const char **)(argv + 1));
    if (operand_index < 0)
	bu_exit(1, "%s", bu_vls_cstr(&msg));
    bu_vls_free(&msg);
    if (args.help) {
	char *help = bu_arg_schema_help(&pixmorph_schema, "pixmorph");
	bu_flog(stdout, "%s", help ? help : "");
	bu_free(help, "pixmorph help");
	return 0;
    }
    if (isatty(fileno(stdout)))
	bu_exit(1, "pixmorph requires redirected standard output\n");

    picAname = argv[operand_index + 1];
    picBname = argv[operand_index + 2];
    linesfilename = argv[operand_index + 3];
    if (!bu_arg_double_range_from_str(NULL, &warpfrac,
	    argv[operand_index + 4], 0.0, 1.0)
	|| !bu_arg_double_range_from_str(NULL, &dissolve,
	    argv[operand_index + 5], 0.0, 1.0))
	bu_exit(1, "pixmorph: internal operand validation failure\n");
    dissolvefrac = (int)(255.0*dissolve + 0.5);

    picA = fopen(picAname, "rb");
    if (picA == NULL) {
	fprintf(stderr, "pixmorph: cannot open %s\n", picAname);
	return 1;
    }
    picB = fopen(picBname, "rb");
    if (picB == NULL) {
	fprintf(stderr, "pixmorph: cannot open %s\n", picBname);
	return 1;
    }
    linesfile = fopen(linesfilename, "rb");
    if (linesfile == NULL) {
	fprintf(stderr, "pixmorph: cannot open %s\n", linesfilename);
	return 1;
    }

    if (args.autosize) {
	if (fb_common_file_size(&args.width, &args.height, picAname, 3) == 0) {
	    fprintf(stderr, "pixmorph: unable to autosize\n");
	    return 1;
	}
    } else {
	struct stat sb;

	if (stat(picAname, &sb) < 0) {
	    perror("pixmorph: unable to stat file:");
	    return 1;
	}

	if (args.width > 0) {
	    args.height = sb.st_size/(3*args.width);
	    fprintf(stderr, "width = %lu, size = %ld, so height = %lu\n",
		    (unsigned long)args.width, (long)sb.st_size, (unsigned long)args.height);
	} else if (args.height > 0) args.width = sb.st_size/(3*args.height);

	if (args.width == 0 || args.height == 0) {
	    fprintf(stderr, "pixmorph: Bogus image dimensions: %lu %lu\n",
		    (unsigned long)args.width, (unsigned long)args.height);
	    return 1;
	}
    }

    if (args.width == 0 || args.height == 0) {
	fprintf(stderr, "pixmorph: Bogus image dimensions: %zu %zu\n",
		args.width, args.height);
	return 1;
    }
    if (args.height > (size_t)INT_MAX / 3 / args.width) {
	fprintf(stderr, "pixmorph: image dimensions are too large\n");
	return 1;
    }
    pixel_count = args.width * args.height;
    image_width = (long int)args.width;
    image_height = (long int)args.height;

    /* Allocate memory for our bag o' pixels. */
    pa = (unsigned char *)bu_malloc(pixel_count*3, "pa");
    pb = (unsigned char *)bu_malloc(pixel_count*3, "pb");
    wa = (unsigned char *)bu_malloc(pixel_count*3, "wa");
    wb = (unsigned char *)bu_malloc(pixel_count*3, "wb");
    morph = (unsigned char *)bu_malloc(pixel_count*3, "morph");

    /* The following is our memorizing table for weight calculation. */
    for (i = 0; i < MAXLEN; i++)
	weightlookup[i] = -1.0;

    fprintf(stderr, "pixmorph: Reading images and lines file.\n");

    if (pix_readpixels(picA, pixel_count, pa) < pixel_count) {
	fprintf(stderr, "Error reading %zu pixels from %s\n",
		pixel_count, picAname);
	return 1;
    }
    if (pix_readpixels(picB, pixel_count, pb) < pixel_count) {
	fprintf(stderr, "Error reading %zu pixels from %s\n",
		pixel_count,  picBname);
	return 1;
    }
    fclose(picA);
    fclose(picB);

    /* Process the lines file. */

    lines_headerinfo(linesfile, &a, &b, &p, &numlines);
    lines = (struct lineseg *)bu_malloc(numlines * sizeof(struct lineseg), "lines");
    numlines = lines_read(linesfile, numlines, lines,
			  image_width, image_height, warpfrac, p*b);
    fprintf(stderr, "pixmorph: %ld line segments read\n", numlines);

    /* Warp the images */

    fprintf(stderr,
	    "pixmorph: Warping first image into first intermediate image.\n");
    warp_image(wa, pa, lines, FIRST, image_width, image_height, numlines, a, b);
    fprintf(stderr,
	    "pixmorph: Warping second image into second intermediate image.\n");
    warp_image(wb, pb, lines, LAST, image_width, image_height, numlines, a, b);

    /* Do the dissolve */

    fprintf(stderr,
	    "pixmorph: Performing cross-dissolve between first and second\n");
    fprintf(stderr, "pixmorph: intermediate images.\n");
    cross_dissolve(morph, wa, wb, dissolvefrac, pixel_count);

    /* All done.  Write everything out to a file and quit. */

    pix_writepixels(pixel_count, morph);

    fprintf(stderr, "pixmorph: Morph complete.\n");

    /* memory deallocation. */
    bu_free(pa, "pa");
    bu_free(pb, "pb");
    bu_free(wa, "wa");
    bu_free(wb, "wb");
    bu_free(morph, "morph");
    bu_free(lines, "lines");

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
