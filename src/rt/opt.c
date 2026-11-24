/*                           O P T . C
 * BRL-CAD
 *
 * Copyright (c) 1989-2026 United States Government as represented by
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
/** @file rt/opt.c
 *
 * Option handling for Ray Tracing main program.
 *
 */

#include "common.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>
#include <math.h>
#include <string.h>

#include "bu/app.h"
#include "bu/debug.h"
#include "bu/file.h"
#include "bu/getopt.h"
#include "bu/malloc.h"
#include "bu/arg.h"
#include "bu/parallel.h"
#include "bu/path.h"
#include "bu/units.h"
#include "bn/str.h"
#include "vmath.h"
#include "raytrace.h"
#include "dm.h"

#include "./rtuif.h"
#include "./ext.h"


/* Note: struct parsing requires no space after the commas.  take care
 * when formatting this file.  if the compile breaks here, it means
 * that spaces got inserted incorrectly.
 */
#define COMMA ','

int rt_verbosity = -1;        /* blather incessantly by default */

size_t width = 0;                /* # of pixels in X */
size_t height = 0;                /* # of lines in Y */


/***** Variables shared with viewing model *** */
int doubles_out = 0;        /* u_char or double .pix output file */
fastf_t azimuth = 0.0, elevation = 0.0;
int lightmodel = 0;                /* Select lighting model */
int rpt_overlap = 1;        /* report overlapping region names */
int default_background = 1; /* Default is black */
int output_is_binary = 1;        /* !0 means output file is binary */

/**
 * When non-zero, embed scene + camera metadata into the output PNG as
 * tEXt chunks so that icv_diff / imgdiff can later reconstruct the
 * exact nirt shotlines for any differing pixel.
 * Enable with:  rt ... -c 'set embed_icv_metadata=1'
 */
int embed_icv_metadata = 0;

/***** end of sharing with viewing model *****/

/***** variables shared with worker() ******/
int query_x = 0;
int query_y = 0;
int Query_one_pixel = 0;
int query_optical_debug  = 0;
int query_debug = 0;
int stereo = 0;                         /* stereo viewing */
int hypersample = 0;                    /* number of extra rays to fire */
unsigned int jitter = 0;                /* ray jitter control variable */
int deterministic_jitter = 0;           /* seed cell jitter by pixel instead of worker */
fastf_t rt_perspective = (fastf_t)0.0;  /* presp (degrees X) 0 => ortho */
fastf_t aspect = (fastf_t)1.0;          /* view aspect ratio X/Y (needs to be 1.0 for g/G options) */
vect_t dx_model;                        /* view delta-X as model-space vect */
vect_t dy_model;                        /* view delta-Y as model-space vect */
vect_t dx_unit;                         /* view delta-X as unit-len vect */
vect_t dy_unit;                         /* view delta-Y as unit-len vect */
fastf_t cell_width = (fastf_t)0.0;      /* model space grid cell width */
fastf_t cell_height = (fastf_t)0.0;     /* model space grid cell height */
int cell_newsize = 0;                   /* new grid cell size */
point_t eye_model = {(fastf_t)0.0, (fastf_t)0.0, (fastf_t)0.0}; /* model-space location of eye */
fastf_t eye_backoff = (fastf_t)M_SQRT2; /* dist from eye to center */
mat_t Viewrotscale = { (fastf_t)0.0, (fastf_t)0.0, (fastf_t)0.0, (fastf_t)0.0,
		       (fastf_t)0.0, (fastf_t)0.0, (fastf_t)0.0, (fastf_t)0.0,
		       (fastf_t)0.0, (fastf_t)0.0, (fastf_t)0.0, (fastf_t)0.0,
		       (fastf_t)0.0, (fastf_t)0.0, (fastf_t)0.0, (fastf_t)0.0};
fastf_t viewsize = (fastf_t)0.0;
int incr_mode = 0;                      /* !0 for incremental resolution */
int full_incr_mode = 0;                 /* !0 for fully incremental resolution */
size_t incr_level = 0;                  /* current incremental level */
size_t incr_nlevel = 0;                 /* number of levels */
size_t full_incr_sample = 0;            /* current fully incremental sample */
size_t full_incr_nsamples = 0;          /* number of samples in the fully incremental mode */
ssize_t npsw = 1;                        /* number of worker PSWs to run */
struct resource resource[MAX_PSW] = {RT_RESOURCE_INIT_ZERO};      /* memory resources */
int top_down = 0;                       /* render image top-down or bottom-up (default) */
int random_mode = 0;                    /* Mode to shoot rays at random directions */
int opencl_mode = 0;                    /* enable/disable OpenCL */
/***** end variables shared with worker() *****/

/***** Photon Mapping Variables *****/
double pmargs[9];
char pmfile[255];
/***** ************************ *****/

/***** variables shared with do.c *****/
int objc = 0;                           /* Number of cmd-line treetops */
char **objv = (char **)NULL;            /* array of treetop strings */
struct bu_ptbl *cmd_objs = NULL;        /* container for command specified objects */
char *string_pix_start = (char *)NULL;  /* string spec of starting pixel */
char *string_pix_end = (char *)NULL;    /* string spec of ending pixel */
int pix_start = -1;                     /* pixel to start at */
int pix_end = 0;                        /* pixel to end at */
int matflag = 0;                        /* read matrix from stdin */
int desiredframe = 0;                   /* frame to start at */
int finalframe = -1;                    /* frame to halt at */
int curframe = 0;                       /* current frame number,
					 * also shared with view.c */
char *outputfile = (char *)NULL;        /* name of base of output file */
const char *animation_file = NULL;
int benchmark = 0;                      /* No random numbers:  benchmark */

int sub_grid_mode = 0;                  /* mode to raytrace a rectangular portion of view */
int sub_xmin = 0;                       /* lower left of sub rectangle */
int sub_ymin = 0;
int sub_xmax = 0;                       /* upper right of sub rectangle */
int sub_ymax = 0;

/**
 * If this variable is set to zero, then "air" solids in the model
 * will be entirely discarded.
 * If this variable is set non-zero, then "air" solids will be
 * retained, and can be expected to show up in the partition lists.
 */
int use_air = 0;                        /* whether librt should handle air */

int save_overlaps = 0;                  /* flag for setting rti_save_overlaps */

int rtg_parallel = 0;

/***** end variables shared with do.c *****/


/***** variables shared with view.c *****/
double airdensity = 0.0;                /* is the scene hazy (we shade the void space) */
double haze[3] = { 0.8, 0.9, 0.99 };    /* color of the haze */
int do_kut_plane = 0;
plane_t kut_plane;

double units = 1.0;
int default_units = 1;
int model_units = 0;

/***** end variables shared with view.c *****/

const char *densityfile = NULL;       /* name of density file */

/* temporary kludge to get rt to use a tighter tolerance for raytracing */
fastf_t rt_dist_tol = (fastf_t)0.0005;  /* Value for rti_tol.dist */

fastf_t rt_perp_tol = (fastf_t)0.0;     /* Value for rti_tol.perp */
char *framebuffer = NULL;       /* desired framebuffer */

/**
 * Space partitioning algorithm to use.  The default is the
 * non-uniform binary spatial partitioning tree; librt prep may override
 * this at runtime via LIBRT_SPACE_PARTITION.
 */
int space_partition = RT_PART_NUBSPT;

#define MAX_WIDTH (32*1024)


/* this helper function is used to increase a bit variable through
 * five levels (8 bits set at a time, 0 through level 4).  this can be
 * used to incrementally increase uint32 bits as typically used for
 * verbose and/or debug printing.
 */
static unsigned int
increase_level(unsigned int bits)
{
    if ((bits & 0x000000ff) != 0x000000ff)
	bits |= 0x000000ff;
    else if ((bits & 0x0000ff00) != 0x0000ff00)
	bits |= 0x0000ff00;
    else if ((bits & 0x00ff0000) != 0x00ff0000)
	bits |= 0x00ff0000;
    else if ((bits & 0xff000000) != 0xff000000)
	bits |= 0xff000000;

    return bits;
}


/* -----------------------------------------------------------------------
 * File-scope state used by option callbacks.  Reset at the start of each
 * get_args() call so that re-entrant callers (cm_opt in do.c) work correctly.
 * ----------------------------------------------------------------------- */

/* Set to 1 if the user requests help (-h / -?) */
static int want_help = 0;

#define RT_ARG_CHECK_ARGV0(_msg, _argc, _argv, _name) do { \
	if ((_argc) < 1 || !(_argv) || !(_argv)[0] || (_argv)[0][0] == '\0') { \
	    if ((_msg)) bu_vls_printf((_msg), "ERROR: missing required argument: %s\n", (_name)); \
	    return -1; \
	} \
    } while (0)


/* =======================================================================
 * Command-specific argument processors
 *
 * Each processor follows the historical rt callback contract:
 *   returns -1  on error
 *   returns  0  if no argv entry was consumed (flag-style option)
 *   returns  N  (>0) for the number of argv entries consumed
 *
 * Several processors have cumulative side effects.  BU_ARG invokes their
 * adapters with NULL storage for side-effect-free syntax validation, so the
 * adapters do not call these processors during that pass.
 * ======================================================================= */


/* -q / --rand-table-size */
static int
rt_opt_rand_table(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    int i;
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "rand-table-size");
    i = atoi(argv[0]);
    if (i <= 0)
	bu_exit(EXIT_FAILURE, "-q %d is < 0\n", i);
    if (i > BN_RANDHALFTABSIZE)
	bu_exit(EXIT_FAILURE, "-q %d is > maximum (%d)\n", i, BN_RANDHALFTABSIZE);
    bn_randhalftabsize = i;
    return 1;
}


/* -m / --haze  density,r,g,b */
static int
rt_opt_haze(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    int n;
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "haze");
    n = sscanf(argv[0], "%lg,%lg,%lg,%lg",
	       &airdensity, &haze[RED], &haze[GRN], &haze[BLU]);
    if (n != 4) {
	/* try with spaces after commas */
	n = sscanf(argv[0], "%lg, %lg, %lg, %lg",
		   &airdensity, &haze[RED], &haze[GRN], &haze[BLU]);
    }
    if (n != 4)
	bu_exit(EXIT_FAILURE, "ERROR: bad air density or haze 0.0-to-1.0 RGB values\n");
    return 1;
}


/* -j / --subgrid  xmin,ymin,xmax,ymax */
static int
rt_opt_subgrid(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    char *cp;
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "subgrid");
    cp = (char *)argv[0];
    sub_xmin = atoi(cp);
    while (*cp >= '0' && *cp <= '9') cp++;
    while (*cp && (*cp < '0' || *cp > '9')) cp++;
    sub_ymin = atoi(cp);
    while (*cp >= '0' && *cp <= '9') cp++;
    while (*cp && (*cp < '0' || *cp > '9')) cp++;
    sub_xmax = atoi(cp);
    while (*cp >= '0' && *cp <= '9') cp++;
    while (*cp && (*cp < '0' || *cp > '9')) cp++;
    sub_ymax = atoi(cp);
    bu_log("Sub-rectangle: (%d, %d) (%d, %d)\n",
	   sub_xmin, sub_ymin, sub_xmax, sub_ymax);
    if (sub_xmin >= 0 && sub_xmin < sub_xmax &&
	sub_ymin >= 0 && sub_ymin < sub_ymax) {
	sub_grid_mode = 1;
    } else {
	sub_grid_mode = 0;
	bu_log("WARNING: bad sub-rectangle, ignored\n");
    }
    return 1;
}


/* -k / --cut-plane  xd,yd,zd,dist OR x,y,z,nx,ny,nz OR x,y,z */
static int
rt_opt_cut_plane(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    fastf_t f;
    point_t pt;
    vect_t nrml;
    const char *arg = argv[0];
    char *scan_arg;
    double scan[6];
    int n;
    size_t i, j, len;
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "cut-plane");
    do_kut_plane = 1;

    len = strlen(arg);
    scan_arg = (char *)bu_malloc(len + 1, "cut-plane parse buffer");
    for (i = 0, j = 0; i < len; i++) {
	if (!isspace((unsigned char)arg[i]))
	    scan_arg[j++] = arg[i];
    }
    scan_arg[j] = '\0';

    n = sscanf(scan_arg, "%lg,%lg,%lg,%lg,%lg,%lg",
	       &scan[0], &scan[1], &scan[2], &scan[3], &scan[4], &scan[5]);
    if (n == 6) {
	VSET(pt, scan[0], scan[1], scan[2]);
	VSET(nrml, scan[3], scan[4], scan[5]);
	f = MAGNITUDE(nrml);
	if (f <= SQRT_SMALL_FASTF)
	    bu_exit(EXIT_FAILURE, "ERROR: bad normal for cutting plane, length=%g\n", f);
	VUNITIZE(nrml);
	VMOVE(kut_plane, nrml);
	/* Plane form is N . X = d, so derive d from the supplied point. */
	kut_plane[W] = VDOT(pt, nrml);
	bu_free(scan_arg, "cut-plane parse buffer");
	return 1;
    }

    n = sscanf(scan_arg, "%lg,%lg,%lg,%lg",
	       &scan[0], &scan[1], &scan[2], &scan[3]);
    if (n == 3) {
	VSET(pt, scan[0], scan[1], scan[2]);
	VSET(nrml, scan[0], scan[1], scan[2]);
	f = MAGNITUDE(nrml);
	if (f <= SQRT_SMALL_FASTF)
	    bu_exit(EXIT_FAILURE, "ERROR: bad normal for cutting plane, length=%g\n", f);
	VUNITIZE(nrml);
	VMOVE(kut_plane, nrml);
	kut_plane[W] = VDOT(pt, nrml);
	bu_free(scan_arg, "cut-plane parse buffer");
	return 1;
    }
    bu_free(scan_arg, "cut-plane parse buffer");
    if (n != 4)
	bu_exit(EXIT_FAILURE, "ERROR: bad cutting plane, expected xdir,ydir,zdir,dist or x,y,z,nx,ny,nz or x,y,z\n");
    HMOVE(kut_plane, scan); /* double to fastf_t */
    f = MAGNITUDE(kut_plane);
    if (f <= SQRT_SMALL_FASTF)
	bu_exit(EXIT_FAILURE, "ERROR: bad normal for cutting plane, length=%g\n", f);
    f = 1.0 / f;
    VSCALE(kut_plane, kut_plane, f);
    kut_plane[W] *= f;
    return 1;
}


/* -, / --space-partition  (temporarily disabled) */
static int
rt_opt_comma_disabled(struct bu_vls *UNUSED(msg), size_t UNUSED(argc), const char **UNUSED(argv), void *UNUSED(set_var))
{
    /* This disabled option must never silently continue. */
    bu_exit(EXIT_FAILURE,
	    "ERROR: the -,N space-partition option is temporarily disabled.\n"
	    "       Long-option support (--space-partition) will be enabled in a future update.\n");
    return -1; /* unreachable; keeps the compiler happy */
}


/* -c / --command  "script_command" */
static int
rt_opt_command(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "command");
    (void)rt_do_cmd((struct rt_i *)0, argv[0], rt_do_tab);
    return 1;
}


/* -C / --background  #/#/#  (parse color, then invoke rt_do_cmd) */
static int
rt_opt_bgcolor(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    struct bu_color color = BU_COLOR_INIT_ZERO;
    char buf[128] = {0};
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "background");
    if (!bu_color_from_str(&color, argv[0]))
	bu_exit(EXIT_FAILURE, "ERROR: invalid color string: '%s'\n", argv[0]);
    snprintf(buf, sizeof(buf), "set background=%f/%f/%f",
	    color.buc_rgb[RED], color.buc_rgb[GRN], color.buc_rgb[BLU]);
    (void)rt_do_cmd((struct rt_i *)0, buf, rt_do_tab);
    return 1;
}


/* -T / --tolerance  dist[/perp] or dist[,perp] */
static int
rt_opt_tolerance(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    double f = 0;
    const char *cp;
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "tolerance");
    if (sscanf(argv[0], "%lf", &f) == 1) {
	if (f > 0)
	    rt_dist_tol = f;
    }
    f = 0;
    if ((cp = strchr(argv[0], '/')) ||
	(cp = strchr(argv[0], COMMA))) {
	if (sscanf(cp+1, "%lf", &f) == 1) {
	    if (f > 0 && f < 1)
		rt_perp_tol = f;
	}
    }
    bu_log("Using tolerance dist=%lg perp=%lg\n", rt_dist_tol, rt_perp_tol);
    return 1;
}


/* -I / --objects-file  file  (load object list from a text file) */
static int
rt_opt_objects_file(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    FILE *objsfile = NULL;
    struct bu_vls oline = BU_VLS_INIT_ZERO;
    int oid;
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "objects-file");
    if (!bu_file_exists(argv[0], NULL))
	bu_exit(1, "Object list file %s not found, aborting\n", argv[0]);
    if ((objsfile = fopen(argv[0], "r")) == NULL)
	bu_exit(1, "Unable to open object list file %s, aborting\n", argv[0]);
    objc = 0;
    while (bu_vls_gets(&oline, objsfile) >= 0) {
	objc++;
	bu_vls_trunc(&oline, 0);
    }
    fclose(objsfile);
    if (objc) {
	objv = (char **)bu_calloc(objc+1, sizeof(char *), "obj array");
	objsfile = fopen(argv[0], "r");
	oid = 0;
	bu_vls_trunc(&oline, 0);
	while (bu_vls_gets(&oline, objsfile) >= 0) {
	    objv[oid] = bu_strdup(bu_vls_addr(&oline));
	    bu_vls_trunc(&oline, 0);
	    oid++;
	}
	fclose(objsfile);
    }
    bu_vls_free(&oline);
    return 1;
}


/* -J / --jitter  #  (unsigned hex bit-vector) */
static int
rt_opt_jitter(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "jitter");
    sscanf(argv[0], "%x", &jitter);
    return 1;
}


/* -H / --hypersample  #  (also enables jitter) */
static int
rt_opt_hypersample(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "hypersample");
    hypersample = atoi(argv[0]);
    if (hypersample > 0)
	jitter = 1;
    return 1;
}


/* -F / --framebuffer  fb */
static int
rt_opt_framebuffer(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "framebuffer");
    framebuffer = (char *)argv[0];
    return 1;
}


/* -N / --nmg-debug  #  (hex) */
static int
rt_opt_nmg_debug(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "nmg-debug");
    sscanf(argv[0], "%x", (unsigned int *)&nmg_debug);
    bu_log("NMG_debug=0x%x\n", nmg_debug);
    return 1;
}


/* -x / --rt-debug  #  (hex) */
static int
rt_opt_rt_debug(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "rt-debug");
    sscanf(argv[0], "%x", (unsigned int *)&rt_debug);
    return 1;
}


/* -X / --optical-debug  #  (hex) */
static int
rt_opt_optical_debug(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "optical-debug");
    sscanf(argv[0], "%x", (unsigned int *)&optical_debug);
    return 1;
}


/* -! / --bu-debug  #  (hex) */
static int
rt_opt_bu_debug_cb(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "bu-debug");
    sscanf(argv[0], "%x", (unsigned int *)&bu_debug);
    return 1;
}


/* -s / --size  #  (square width == height) */
static int
rt_opt_size(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    int i;
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "size");
    i = atoi(argv[0]);
    if (i < 1 || i > MAX_WIDTH)
	fprintf(stderr, "squaresize=%d out of range\n", i);
    else
	width = height = i;
    return 1;
}


/* -n / --height  # */
static int
rt_opt_height(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    int i;
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "height");
    i = atoi(argv[0]);
    if (i < 1 || i > MAX_WIDTH)
	fprintf(stderr, "height=%d out of range\n", i);
    else
	height = i;
    return 1;
}


/* -W / --white-background  (flag; calls rt_do_cmd) */
static int
rt_opt_white_bg(struct bu_vls *UNUSED(msg), size_t UNUSED(argc), const char **UNUSED(argv), void *UNUSED(set_var))
{
    (void)rt_do_cmd((struct rt_i *)0, "set background=1.0/1.0/1.0", rt_do_tab);
    default_background = 0;
    return 0; /* no argument consumed */
}


/* -A / --ambient  #
 * Wrapper callback needed because AmbientIntensity is a DLL-imported symbol
 * on Windows, so &AmbientIntensity cannot appear in a static initializer.  */
static int
rt_opt_ambient(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    fastf_t tmp = (fastf_t)0.0;
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "ambient intensity");
    if (!bu_arg_number_from_str(msg, &tmp, argv[0]))
	return -1;
    AmbientIntensity = tmp;
    return 1;
}


/* -w / --width  # */
static int
rt_opt_width(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    int i;
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "width");
    i = atoi(argv[0]);
    if (i < 1 || i > MAX_WIDTH)
	fprintf(stderr, "width=%d out of range\n", i);
    else
	width = i;
    return 1;
}


/* -g / --cell-width  # (mm; also sets cell_newsize) */
static int
rt_opt_cell_width(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "cell-width");
    cell_width = atof(argv[0]);
    cell_newsize = 1;
    return 1;
}


/* -G / --cell-height  # (mm; also sets cell_newsize) */
static int
rt_opt_cell_height(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "cell-height");
    cell_height = atof(argv[0]);
    cell_newsize = 1;
    return 1;
}


/* -a / --azimuth  # (also clears matflag) */
static int
rt_opt_azimuth(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "azimuth");
    if (bn_decode_angle(&azimuth, argv[0]) == 0)
	fprintf(stderr, "WARNING: Unexpected units for azimuth angle, using default value\n");
    matflag = 0;
    return 1;
}


/* -e / --elevation  # (also clears matflag) */
static int
rt_opt_elevation(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "elevation");
    if (bn_decode_angle(&elevation, argv[0]) == 0)
	fprintf(stderr, "WARNING: Unexpected units for elevation angle, using default value\n");
    matflag = 0;
    return 1;
}


/* -l / --light-model  #[,pmargs...] */
static int
rt_opt_light_model(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "light-model");
    /* Get the lighting model number first; only strdup for photon-mapping args */
    lightmodel = atoi(argv[0]);
    if (lightmodel == 7) {
	char *buf = bu_strdup(argv[0]); /* strtok modifies its input */
	char *item;
	(void)strtok(buf, ", "); /* consume the model number itself */
	/* Photon mapping arguments */
	item = strtok(NULL, ", ");
	pmargs[0] = item ? atoi(item) : 16384;  /* Number of Global Photons */
	item = strtok(NULL, ", ");
	pmargs[1] = item ? atof(item) : 50;     /* Percent for Caustic Photons */
	item = strtok(NULL, ", ");
	pmargs[2] = item ? atoi(item) : 10;     /* Irradiance Sample Rays */
	item = strtok(NULL, ", ");
	pmargs[3] = item ? atof(item) : 60.0;   /* Angular Tolerance */
	item = strtok(NULL, ", ");
	pmargs[4] = item ? atoi(item) : 0;      /* Random Seed */
	item = strtok(NULL, ", ");
	pmargs[5] = item ? atoi(item) : 0;      /* Importance Mapping */
	item = strtok(NULL, ", ");
	pmargs[6] = item ? atoi(item) : 0;      /* Irradiance Hypersampling */
	item = strtok(NULL, ", ");
	pmargs[7] = item ? atoi(item) : 0;      /* Visualize Irradiance */
	item = strtok(NULL, ", ");
	pmargs[8] = item ? atof(item) : 1.0;    /* Scale Lumens */
	item = strtok(NULL, ", ");
	if (item)
	    bu_strlcpy(pmfile, item, sizeof(pmfile));
	else
	    pmfile[0] = 0;
	bu_free(buf, "light model arg buf");
    }
    return 1;
}


/* -O / --output-double  file (double-precision .dpix output) */
static int
rt_opt_output_double(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "output-double");
    outputfile = (char *)argv[0];
    doubles_out = 1;
    return 1;
}


/* -o / --output  file (standard pix / png output) */
static int
rt_opt_output(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "output");
    outputfile = (char *)argv[0];
    doubles_out = 0;
    return 1;
}


/* -p / --perspective  # (degrees; 0 = orthographic) */
static int
rt_opt_perspective(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "perspective");
    rt_perspective = atof(argv[0]);
    if (rt_perspective < 0 || rt_perspective > 179) {
	fprintf(stderr, "persp=%g out of range\n", rt_perspective);
	rt_perspective = 0;
    }
    return 1;
}


/* -u / --units  units-string ("model" is special) */
static int
rt_opt_units(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "units");
    if (BU_STR_EQUAL(argv[0], "model")) {
	model_units = 1;
	default_units = 0;
    } else {
	units = bu_units_conversion(argv[0]);
	if (units <= 0.0) {
	    units = 1.0;
	    default_units = 1;
	    bu_log("WARNING: bad units, using default (%s)\n", bu_units_string(units));
	} else {
	    default_units = 0;
	}
    }
    return 1;
}


/* -v / --verbose  [#]
 *
 * Each bare -v increments the verbosity level by one "band" (8 bits).
 * Repeated letters such as -vvv or a hex value such as -v 0x3ff can
 * also be used.  Both forms of combined single-dash options are handled:
 *   -vvvv       -> embedded string "vvv" after the first 'v' char
 *   -v 0xfff    -> separate next argument "0xfff"
 *
 * Side effects are guarded when BU_ARG requests syntax-only validation.
 */
static int
rt_opt_verbose(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    if (argc > 0 && argv && argv[0] && *argv[0] != '\0') {
	const char *cp = argv[0];
	size_t num_v = 1;

	while (*cp == 'v') { num_v++; cp++; }

	if (*cp == '\0') {
	    /* pure string of 'v' characters, e.g. "vvv" from "-vvvv" */
	    if (msg != NULL) {
		size_t j;
		for (j = 0; j < num_v; j++)
		    rt_verbosity = increase_level(rt_verbosity);
		bu_printb("Verbosity:", rt_verbosity, VERBOSE_FORMAT);
		bu_log("\n");
	    }
	    return 1; /* consumed argument */
	}

	if (isxdigit((int)*cp)) {
	    /* hex value, possibly preceded by extra 'v' characters */
	    if (msg != NULL) {
		unsigned int scanned = 0;
		size_t j;
		for (j = 0; j < num_v; j++)
		    rt_verbosity = increase_level(rt_verbosity);
		if (sscanf(cp, "%x", &scanned) == 1)
		    rt_verbosity = (int)scanned;
		bu_printb("Verbosity:", rt_verbosity, VERBOSE_FORMAT);
		bu_log("\n");
	    }
	    return 1; /* consumed argument */
	}
	/* does not look like a verbosity argument; fall through */
    }

    /* no argument consumed: just increment verbosity by one level */
    if (msg != NULL) {
	rt_verbosity = increase_level(rt_verbosity);
	bu_printb("Verbosity:", rt_verbosity, VERBOSE_FORMAT);
	bu_log("\n");
    }
    return 0;
}


/* -P / --cpus  # (negative means "all but N") */
static int
rt_opt_cpus(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "cpus");
    npsw = (ssize_t)atoi(argv[0]);
    return 1;
}


/* -Q / --query-pixel  x,y  (toggles Query_one_pixel) */
static int
rt_opt_query_pixel(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "query-pixel");
    Query_one_pixel = !Query_one_pixel;
    sscanf(argv[0], "%d,%d", &query_x, &query_y);
    return 1;
}


/* -B / --benchmark  (flag; also calls bn_mathtab_constant) */
static int
rt_opt_benchmark(struct bu_vls *UNUSED(msg), size_t UNUSED(argc), const char **UNUSED(argv), void *UNUSED(set_var))
{
    benchmark = 1;
    bn_mathtab_constant();
    return 0; /* no argument consumed */
}


/* -b / --single-pixel  index or "x y"  (also forces npsw=1) */
static int
rt_opt_single_pixel(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    char *end = NULL;
    long pixel;

    RT_ARG_CHECK_ARGV0(msg, argc, argv, "single-pixel");
    errno = 0;
    pixel = strtol(argv[0], &end, 10);
    if (end == argv[0]) {
	bu_vls_printf(msg, "invalid pixel specification: %s", argv[0]);
	return -1;
    }
    while (end && isspace((unsigned char)*end))
	end++;
    if (end && *end == '\0') {
	if (errno != 0 || pixel < 0 || pixel > INT_MAX) {
	    bu_vls_printf(msg, "invalid pixel index: %s", argv[0]);
	    return -1;
	}
	pix_start = (int)pixel;
	pix_end = pix_start;
	string_pix_start = NULL;
    } else {
	string_pix_start = (char *)argv[0];
    }
    npsw = 1; /* cancel running in parallel */
    return 1;
}


/* -V / --view-aspect  #[:#]  (fraction or colon-separated ratio) */
static int
rt_opt_view_aspect(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    fastf_t xx, yy;
    char *cp;
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "view-aspect");
    cp = (char *)argv[0];
    xx = atof(cp);
    while ((*cp >= '0' && *cp <= '9') || *cp == '.') cp++;
    while (*cp && (*cp < '0' || *cp > '9')) cp++;
    yy = atof(cp);
    if (ZERO(yy))
	aspect = xx;
    else
	aspect = xx / yy;
    if (aspect <= 0.0) {
	fprintf(stderr, "Bogus aspect %g, using 1.0\n", aspect);
	aspect = 1.0;
    }
    return 1;
}


/* -R / --no-overlap-report  (flag; sets rpt_overlap=0) */
static int
rt_opt_no_overlap(struct bu_vls *UNUSED(msg), size_t UNUSED(argc), const char **UNUSED(argv), void *UNUSED(set_var))
{
    rpt_overlap = 0;
    return 0; /* no argument consumed */
}


/* -+ / --text-output  t  (sub-option: 't' means text/non-binary output) */
static int
rt_opt_plus(struct bu_vls *msg, size_t argc, const char **argv, void *UNUSED(set_var))
{
    RT_ARG_CHECK_ARGV0(msg, argc, argv, "+");
    switch (argv[0][0]) {
	case 't':
	    output_is_binary = 0;
	    break;
	default:
	    bu_exit(EXIT_FAILURE, "ERROR: unknown option %c\n", argv[0][0]);
    }
    return 1;
}


/* =======================================================================
 * Option descriptor table
 *
 * Each row is:  { shortopt, longopt, arg_helpstr, callback, set_var, help }
 * ======================================================================= */

#define RT_ARG_VALUE_ADAPTER(_name) \
    static int _name##_arg(struct bu_vls *msg, const char *arg, void *storage) { \
	const char *args[] = {arg}; \
	if (!storage) return 0; \
	return _name(msg, 1, args, NULL) < 0 ? -1 : 0; \
    }
#define RT_ARG_FLAG_ADAPTER(_name) \
    static int _name##_arg(struct bu_vls *msg, const char *UNUSED(arg), void *storage) { \
	if (!storage) return 0; \
	return _name(msg, 0, NULL, NULL) < 0 ? -1 : 0; \
    }
#define RT_ARG_OPTIONAL_ADAPTER(_name) \
    static int _name##_arg(struct bu_vls *msg, size_t argc, const char **argv, void *storage) { \
	if (!storage) return 0; \
	return _name(msg, argc, argv, NULL) < 0 ? -1 : 0; \
    }

RT_ARG_VALUE_ADAPTER(rt_opt_output)
RT_ARG_VALUE_ADAPTER(rt_opt_output_double)
RT_ARG_VALUE_ADAPTER(rt_opt_framebuffer)
RT_ARG_VALUE_ADAPTER(rt_opt_size)
RT_ARG_VALUE_ADAPTER(rt_opt_width)
RT_ARG_VALUE_ADAPTER(rt_opt_height)
RT_ARG_VALUE_ADAPTER(rt_opt_bgcolor)
RT_ARG_FLAG_ADAPTER(rt_opt_white_bg)
RT_ARG_FLAG_ADAPTER(rt_opt_no_overlap)
RT_ARG_VALUE_ADAPTER(rt_opt_azimuth)
RT_ARG_VALUE_ADAPTER(rt_opt_elevation)
RT_ARG_VALUE_ADAPTER(rt_opt_perspective)
RT_ARG_VALUE_ADAPTER(rt_opt_view_aspect)
RT_ARG_VALUE_ADAPTER(rt_opt_cell_width)
RT_ARG_VALUE_ADAPTER(rt_opt_cell_height)
RT_ARG_VALUE_ADAPTER(rt_opt_subgrid)
RT_ARG_VALUE_ADAPTER(rt_opt_cut_plane)
RT_ARG_VALUE_ADAPTER(rt_opt_ambient)
RT_ARG_VALUE_ADAPTER(rt_opt_light_model)
RT_ARG_VALUE_ADAPTER(rt_opt_haze)
RT_ARG_VALUE_ADAPTER(rt_opt_hypersample)
RT_ARG_VALUE_ADAPTER(rt_opt_jitter)
RT_ARG_VALUE_ADAPTER(rt_opt_units)
RT_ARG_VALUE_ADAPTER(rt_opt_tolerance)
RT_ARG_VALUE_ADAPTER(rt_opt_command)
RT_ARG_VALUE_ADAPTER(rt_opt_single_pixel)
RT_ARG_VALUE_ADAPTER(rt_opt_query_pixel)
RT_ARG_VALUE_ADAPTER(rt_opt_objects_file)
RT_ARG_VALUE_ADAPTER(rt_opt_plus)
RT_ARG_VALUE_ADAPTER(rt_opt_rand_table)
RT_ARG_OPTIONAL_ADAPTER(rt_opt_verbose)
RT_ARG_VALUE_ADAPTER(rt_opt_rt_debug)
RT_ARG_VALUE_ADAPTER(rt_opt_optical_debug)
RT_ARG_VALUE_ADAPTER(rt_opt_nmg_debug)
RT_ARG_VALUE_ADAPTER(rt_opt_bu_debug_cb)
RT_ARG_VALUE_ADAPTER(rt_opt_cpus)
RT_ARG_FLAG_ADAPTER(rt_opt_benchmark)
RT_ARG_FLAG_ADAPTER(rt_opt_comma_disabled)

static int
rt_arg_report_overlaps(struct bu_vls *UNUSED(msg), const char *UNUSED(arg), void *storage)
{
    if (storage)
	rpt_overlap = 1;
    return 0;
}

static int
rt_arg_read_matrix(struct bu_vls *UNUSED(msg), const char *UNUSED(arg), void *storage)
{
    if (storage)
	matflag = 1;
    return 0;
}

static size_t
rt_arg_verbose_count(size_t available, const char **argv)
{
    const char *start;
    const char *value;

    if (!available || !argv || !argv[0])
	return 0;

    start = argv[0];
    value = start;
    while (*value == 'v')
	value++;

    return ((!*value && value > start) || (*value && isxdigit((int)*value))) ? 1 : 0;
}

static const struct bu_arg_shape rt_arg_verbose_shape = BU_ARG_SHAPE(
    BU_ARG_SHAPE_SCALAR, 0, 1, "an optional hexadecimal verbosity mask",
    rt_arg_verbose_count, NULL);

static size_t
rt_arg_attached_only(size_t UNUSED(available), const char **UNUSED(argv))
{
    return 0;
}

static const struct bu_arg_shape rt_arg_help_shape = BU_ARG_SHAPE(
    BU_ARG_SHAPE_SCALAR, 0, 1, "[=all]", rt_arg_attached_only, NULL);

static int
rt_arg_help_parse(struct bu_vls *msg, const char *arg, void *storage)
{
    int mode = 1;

    if (arg && !BU_STR_EQUAL(arg, "all")) {
	if (msg)
	    bu_vls_strcat(msg, "--help accepts only the optional value 'all'\n");
	return -1;
    }
    if (arg)
	mode = 2;
    if (storage)
	*((int *)storage) = mode;
    return 0;
}

struct rt_arg_state {
    int execute;
    fastf_t eye_backoff;
    int incremental;
    int top_down;
    int stereo;
    int use_air;
    int opencl;
    const char *animation_file;
    const char *density_file;
    int start_frame;
    int end_frame;
    int help;
};

#define RT_ARG_CUSTOM_VALUE(_short, _long, _parser, _metavar, _help) \
    BU_ARG_CUSTOM(_short, _long, struct rt_arg_state, execute, _parser##_arg, _metavar, _help)
#define RT_ARG_CUSTOM_FLAG(_short, _long, _parser, _help) \
    BU_ARG_CUSTOM_FLAG(_short, _long, _long, struct rt_arg_state, execute, _parser##_arg, _help)

static const struct bu_arg_option rt_options[] = {
    /* --- Output -------------------------------------------------------- */
    RT_ARG_CUSTOM_VALUE("o", "output", rt_opt_output, "file",
	"Output image file (e.g. image.pix or image.png)"),
    RT_ARG_CUSTOM_VALUE("O", "output-double", rt_opt_output_double, "file",
	"Output double-precision .dpix file"),
    RT_ARG_CUSTOM_VALUE("F", "framebuffer", rt_opt_framebuffer, "fb",
	"Render to named framebuffer (see FB_FILE)"),

    /* --- Image dimensions ---------------------------------------------- */
    RT_ARG_CUSTOM_VALUE("s", "size", rt_opt_size, "#",
	"Square image size in pixels (default 512)"),
    RT_ARG_CUSTOM_VALUE("w", "width", rt_opt_width, "#",
	"Image width in pixels"),
    RT_ARG_CUSTOM_VALUE("n", "height", rt_opt_height, "#",
	"Image height in scanlines"),

    /* --- Background / overlaps ----------------------------------------- */
    RT_ARG_CUSTOM_VALUE("C", "background", rt_opt_bgcolor, "#/#/#",
	"Background color R/G/B (0-255 or 0.0-1.0)"),
    RT_ARG_CUSTOM_FLAG("W", "white-background", rt_opt_white_bg,
	"White background (255/255/254)"),
    BU_ARG_CUSTOM_FLAG("r", "report-overlaps", "report-overlaps",
	struct rt_arg_state, execute, rt_arg_report_overlaps,
	"Report overlapping region names (on by default)"),
    RT_ARG_CUSTOM_FLAG("R", "no-overlap-report", rt_opt_no_overlap,
	"Suppress overlap region name reports"),

    /* --- View / camera ------------------------------------------------- */
    RT_ARG_CUSTOM_VALUE("a", "azimuth", rt_opt_azimuth, "deg",
	"Auto-size: view azimuth in degrees (conflicts with -M)"),
    RT_ARG_CUSTOM_VALUE("e", "elevation", rt_opt_elevation, "deg",
	"Auto-size: view elevation in degrees (conflicts with -M)"),
    RT_ARG_CUSTOM_VALUE("p", "perspective", rt_opt_perspective, "deg",
	"Perspective angle in degrees (0 <= deg < 180; 0 = ortho)"),
    BU_ARG_VALUE("E", "eye-backoff", struct rt_arg_state, eye_backoff,
	BU_ARG_VALUE_NUMBER, BU_ARG_REQUIRED, "#",
	"Distance from eye to model center (default sqrt(2))"),
    RT_ARG_CUSTOM_VALUE("V", "view-aspect", rt_opt_view_aspect, "#[:#]",
	"View aspect ratio width/height (e.g. 1.33 or 4:3)"),
    BU_ARG_CUSTOM_FLAG("M", "read-matrix", "read-matrix",
	struct rt_arg_state, execute, rt_arg_read_matrix,
	"Read model2view matrix (+ animation script) from stdin"),
    BU_ARG_VALUE(NULL, "animation-file", struct rt_arg_state, animation_file,
	BU_ARG_VALUE_STRING, BU_ARG_REQUIRED, "file",
	"Apply database animation records before loading geometry"),

    /* --- Grid / cells -------------------------------------------------- */
    RT_ARG_CUSTOM_VALUE("g", "cell-width", rt_opt_cell_width, "mm",
	"Grid cell width in mm"),
    RT_ARG_CUSTOM_VALUE("G", "cell-height", rt_opt_cell_height, "mm",
	"Grid cell height in mm"),
    RT_ARG_CUSTOM_VALUE("j", "subgrid", rt_opt_subgrid, "xmin,ymin,xmax,ymax",
	"Raytrace only a sub-rectangle of the view"),
    RT_ARG_CUSTOM_VALUE("k", "cut-plane", rt_opt_cut_plane,
	"xdir,ydir,zdir,dist | x,y,z,nx,ny,nz | x,y,z",
	"Apply a cutting plane (equivalent to subtracting a halfspace)"),

    /* --- Rendering parameters ------------------------------------------ */
    RT_ARG_CUSTOM_VALUE("A", "ambient", rt_opt_ambient, "#",
	"Ambient light intensity as a fraction 0.0-1.0"),
    RT_ARG_CUSTOM_VALUE("l", "light-model", rt_opt_light_model, "#[,args]",
	"Select lighting model (default 0; use -l7,... for photon mapping)"),
    RT_ARG_CUSTOM_VALUE("m", "haze", rt_opt_haze, "d,r,g,b",
	"Atmospheric haze: density and RGB color (e.g. 2.5e-8,.75,.95,.99)"),
    BU_ARG_FLAG("i", "incremental", struct rt_arg_state, incremental,
	"Incremental (progressive) rendering"),
    BU_ARG_FLAG("t", "top-down", struct rt_arg_state, top_down,
	"Render top-to-bottom (default is bottom-up)"),
    BU_ARG_FLAG("S", "stereo", struct rt_arg_state, stereo,
	"Stereo viewing (left eye = red, right eye = blue)"),
    RT_ARG_CUSTOM_VALUE("H", "hypersample", rt_opt_hypersample, "#",
	"Number of extra rays per pixel (also enables -J 1)"),
    RT_ARG_CUSTOM_VALUE("J", "jitter", rt_opt_jitter, "#",
	"Ray jitter bit vector (1=cell jitter, 2=frame shift, 3=both)"),
    RT_ARG_CUSTOM_VALUE("u", "units", rt_opt_units, "units",
	"Display units (\"model\" uses model-space units)"),
    BU_ARG_VALUE("U", "use-air", struct rt_arg_state, use_air,
	BU_ARG_VALUE_INTEGER, BU_ARG_REQUIRED, "#",
	"Whether librt retains air-coded regions (0=off default, 1=on)"),
    RT_ARG_CUSTOM_VALUE("T", "tolerance", rt_opt_tolerance, "#[/#]",
	"Geometry tolerances: dist[/perp] (default 0.005/1e-6)"),
    BU_ARG_VALUE("z", "opencl", struct rt_arg_state, opencl,
	BU_ARG_VALUE_INTEGER, BU_ARG_REQUIRED, "#",
	"Enable OpenCL-accelerated raytracing (must be compiled in)"),

    /* --- Animation / scripting ----------------------------------------- */
    RT_ARG_CUSTOM_VALUE("c", "command", rt_opt_command, "cmd",
	"Execute an rt script command before raytracing"),
    BU_ARG_VALUE("d", "density-file", struct rt_arg_state, density_file,
	BU_ARG_VALUE_FILE, BU_ARG_REQUIRED, "file", "Density definitions file"),
    BU_ARG_VALUE("D", "start-frame", struct rt_arg_state, start_frame,
	BU_ARG_VALUE_INTEGER, BU_ARG_REQUIRED, "#",
	"Starting frame number for animation"),
    BU_ARG_VALUE("K", "end-frame", struct rt_arg_state, end_frame,
	BU_ARG_VALUE_INTEGER, BU_ARG_REQUIRED, "#",
	"Ending (kill-after) frame number for animation"),

    /* --- Single-pixel / sub-image ------------------------------------- */
    RT_ARG_CUSTOM_VALUE("b", "single-pixel", rt_opt_single_pixel, "index|\"x y\"",
	"Shoot one debug ray at a pixel index or (x, y); forces serial execution"),
    RT_ARG_CUSTOM_VALUE("Q", "query-pixel", rt_opt_query_pixel, "x,y",
	"Compute full image but enable debug for pixel (x,y)"),

    /* --- Object input -------------------------------------------------- */
    RT_ARG_CUSTOM_VALUE("I", "objects-file", rt_opt_objects_file, "file",
	"Load object names from a text file (one per line)"),

    /* --- Output format ------------------------------------------------- */
    RT_ARG_CUSTOM_VALUE("+", "text-output", rt_opt_plus, "t",
	"Output mode modifier: 't' selects non-binary (text) output"),

    /* --- Random-table size (DEPRECATED SHORT FORM: -q commonly means --quiet) */
    RT_ARG_CUSTOM_VALUE("q", "rand-table-size", rt_opt_rand_table, "#",
	"Size of random-number half-table (default BN_RANDHALFTABSIZE)"),

    /* --- Developer / debugging ----------------------------------------- */
    BU_ARG_OPTION_SHAPED("v", "verbose", "verbose", struct rt_arg_state, execute,
	BU_ARG_VALUE_CUSTOM, "[#]",
	"Verbosity level; repeat (-vvvv) or give hex value (-v 0xff010030)",
	BU_ARG_OPTIONAL, &rt_arg_verbose_shape, rt_opt_verbose_arg),
    RT_ARG_CUSTOM_VALUE("x", "rt-debug", rt_opt_rt_debug, "#",
	"librt debug flags (hexadecimal bit vector, see raytrace.h)"),
    RT_ARG_CUSTOM_VALUE("X", "optical-debug", rt_opt_optical_debug, "#",
	"rt optical/program debug flags (hexadecimal)"),
    RT_ARG_CUSTOM_VALUE("N", "nmg-debug", rt_opt_nmg_debug, "#",
	"libnmg debug flags (hexadecimal, see nmg.h)"),
    RT_ARG_CUSTOM_VALUE("!", "bu-debug", rt_opt_bu_debug_cb, "#",
	"libbu debug flags (hexadecimal, see bu.h); -!1 causes bu_bomb core dump"),
    RT_ARG_CUSTOM_VALUE("P", "cpus", rt_opt_cpus, "#",
	"Max processor cores to use (negative = all but N)"),
    RT_ARG_CUSTOM_FLAG("B", "benchmark", rt_opt_benchmark,
	"Benchmark mode: disable all intentional randomness (dither, etc.)"),

    /* --- Space partition (temporarily disabled) ------------------------ */
    RT_ARG_CUSTOM_FLAG(",", NULL, rt_opt_comma_disabled,
	"Space partition algorithm selector (temporarily disabled)"),

    /* --- Help ---------------------------------------------------------- */
    {"h", "help", "help", "all",
	"Print help and exit; use --help=all for advanced options",
	BU_ARG_VALUE_CUSTOM, offsetof(struct rt_arg_state, help), rt_arg_help_parse,
	NULL, NULL, NULL, 0, 0, NULL, BU_ARG_OPTIONAL, &rt_arg_help_shape,
	NULL, NULL, BU_ARG_VALUE_RANGE_NONE, BU_ARG_SHAPE_SCALAR},
    BU_ARG_ALIAS("?", NULL, "help", 1),

    BU_ARG_OPTION_NULL
};

static const struct bu_arg_operand rt_operands[] = {
    BU_ARG_OPERAND("model.g", BU_ARG_VALUE_FILE, 0, 1,
	"Input BRL-CAD database", NULL),
    BU_ARG_OPERAND("object", BU_ARG_VALUE_STRING, 0, BU_ARG_COUNT_UNLIMITED,
	"Object to raytrace", NULL),
    BU_ARG_OPERAND_NULL
};

static const struct bu_arg_help_group rt_help_groups[] = {
    BU_ARG_HELP_GROUP("Output", NULL, "output", BU_ARG_VISIBILITY_DEFAULT),
    BU_ARG_HELP_GROUP("Image dimensions", NULL, "size", BU_ARG_VISIBILITY_DEFAULT),
    BU_ARG_HELP_GROUP("Background and overlaps", NULL, "background", BU_ARG_VISIBILITY_DEFAULT),
    BU_ARG_HELP_GROUP("View and camera", NULL, "azimuth", BU_ARG_VISIBILITY_DEFAULT),
    BU_ARG_HELP_GROUP("Grid and cells", NULL, "cell-width", BU_ARG_VISIBILITY_ADVANCED),
    BU_ARG_HELP_GROUP("Rendering", NULL, "ambient", BU_ARG_VISIBILITY_DEFAULT),
    BU_ARG_HELP_GROUP("Animation and scripting", NULL, "command", BU_ARG_VISIBILITY_ADVANCED),
    BU_ARG_HELP_GROUP("Pixel selection", NULL, "single-pixel", BU_ARG_VISIBILITY_ADVANCED),
    BU_ARG_HELP_GROUP("Object input", NULL, "objects-file", BU_ARG_VISIBILITY_ADVANCED),
    BU_ARG_HELP_GROUP("Output format", NULL, "text-output", BU_ARG_VISIBILITY_ADVANCED),
    BU_ARG_HELP_GROUP("Randomization", NULL, "rand-table-size", BU_ARG_VISIBILITY_ADVANCED),
    BU_ARG_HELP_GROUP("Diagnostics and performance", NULL, "verbose", BU_ARG_VISIBILITY_ADVANCED),
    BU_ARG_HELP_GROUP("Help", NULL, "help", BU_ARG_VISIBILITY_DEFAULT),
    BU_ARG_HELP_GROUP_NULL
};
static const struct bu_arg_option_visibility rt_option_visibility[] = {
    BU_ARG_OPTION_VISIBILITY("opencl", BU_ARG_VISIBILITY_ADVANCED),
    BU_ARG_OPTION_VISIBILITY(",", BU_ARG_VISIBILITY_INTERNAL),
    BU_ARG_OPTION_VISIBILITY_NULL
};
static const struct bu_arg_presentation rt_presentation =
    BU_ARG_PRESENTATION(rt_help_groups, rt_option_visibility, NULL);

static const struct bu_arg_schema rt_schema = BU_ARG_SCHEMA_PRESENTED(
    "rt", "Raytrace a BRL-CAD model", rt_options, rt_operands,
    BU_ARG_PARSE_INTERSPERSED,
    BU_ARG_SCHEMA_META_HELP(NULL, NULL, NULL, NULL, NULL), &rt_presentation);

enum { RT_ARG_ENABLED_UNCHANGED = -1 };

struct rt_arg_option_override {
    const char *option;
    const char *canonical;
    const char *longopt;
    const char *argument;
    const char *help;
    int enabled;
};

struct rt_arg_profile {
    const char *program;
    const char *help;
    const struct rt_arg_option_override *overrides;
    const char * const *active_specialized_options;
};

#define RT_ARG_OVERRIDE(_option, _canonical, _long, _argument, _help) \
    {_option, _canonical, _long, _argument, _help, RT_ARG_ENABLED_UNCHANGED}
#define RT_ARG_HELP_OVERRIDE(_option, _argument, _help) \
    RT_ARG_OVERRIDE(_option, NULL, NULL, _argument, _help)
#define RT_ARG_INACTIVE(_option) \
    {_option, NULL, NULL, NULL, NULL, 0}
#define RT_ARG_OVERRIDE_NULL \
    {NULL, NULL, NULL, NULL, NULL, RT_ARG_ENABLED_UNCHANGED}

static const char * const rt_specialized_options[] = {
    "output-double", "ambient", "light-model", "haze", "incremental",
    "top-down", "units", "density-file", NULL
};
static const char * const rt_renderer_options[] = {
    "output-double", "ambient", "light-model", "haze", "incremental",
    "top-down", NULL
};
static const char * const rtarea_options[] = {"incremental", "units", NULL};
static const char * const rtedge_options[] = {"incremental", "top-down", NULL};
static const char * const rthide_options[] = {"ambient", NULL};
static const char * const rtsil_options[] = {"incremental", "top-down", NULL};
static const char * const rtweight_options[] = {"density-file", NULL};
static const char * const rtxray_options[] = {
    "ambient", "light-model", "incremental", "top-down", NULL
};
static const char * const rtdepth_options[] = {"incremental", "top-down", NULL};

static const struct rt_arg_option_override rtarea_overrides[] = {
    RT_ARG_HELP_OVERRIDE("units", "units",
	"Set reported area and length units (default mm)"),
    RT_ARG_HELP_OVERRIDE("use-air", "#",
	"Include air regions in area analysis (default 1)"),
    RT_ARG_OVERRIDE("command", "area-control", "area-control", "command",
	"Set rtarea auxiliary controls (see rtarea(1))"),
    RT_ARG_INACTIVE("background"),
    RT_ARG_INACTIVE("white-background"),
    RT_ARG_OVERRIDE_NULL
};

static const struct rt_arg_option_override rtcheck_overrides[] = {
    RT_ARG_HELP_OVERRIDE("output", "file",
	"Write overlap geometry to a UNIX plot file"),
    RT_ARG_OVERRIDE("report-overlaps", "unique-overlaps", "unique-overlaps",
	NULL, "Report only unique overlaps"),
    RT_ARG_INACTIVE("background"),
    RT_ARG_INACTIVE("white-background"),
    RT_ARG_OVERRIDE_NULL
};

static const struct rt_arg_option_override rtedge_overrides[] = {
    RT_ARG_OVERRIDE("command", "edge-control", "edge-control", "command",
	"Set edge-detection controls (see rtedge(1))"),
    RT_ARG_OVERRIDE_NULL
};

static const struct rt_arg_option_override rtg3_overrides[] = {
    RT_ARG_HELP_OVERRIDE("output", "file",
	"Write GIFT-3 shotlines to this file (default stdout)"),
    RT_ARG_HELP_OVERRIDE("use-air", "#",
	"Include air regions in shotline output (default 1)"),
    RT_ARG_OVERRIDE("command", "g3-control", "g3-control", "command",
	"Set GIFT-3 shotline controls (see rtg3(1))"),
    RT_ARG_INACTIVE("background"),
    RT_ARG_INACTIVE("white-background"),
    RT_ARG_OVERRIDE_NULL
};

static const struct rt_arg_option_override rthide_overrides[] = {
    RT_ARG_HELP_OVERRIDE("output", "file",
	"Write hidden lines to a UNIX plot file (default stdout)"),
    RT_ARG_OVERRIDE("ambient", "angle", "angle", "degrees",
	"Set the surface-normal angle threshold (default 5 degrees)"),
    RT_ARG_OVERRIDE_NULL
};

static const struct rt_arg_option_override rtsil_overrides[] = {
    RT_ARG_HELP_OVERRIDE("output", "file",
	"Write the binary silhouette image to this file"),
    RT_ARG_OVERRIDE("command", "silhouette-control", "silhouette-control",
	"command", "Set silhouette foreground and background intensities"),
    RT_ARG_OVERRIDE_NULL
};

static const struct rt_arg_option_override rtweight_overrides[] = {
    RT_ARG_HELP_OVERRIDE("output", "file",
	"Write weights and moments to this file"),
    RT_ARG_HELP_OVERRIDE("density-file", "file",
	"Read material density definitions from this file"),
    RT_ARG_OVERRIDE("report-overlaps", "region-mass", "region-mass", NULL,
	"Report the mass of each region verbosely"),
    RT_ARG_INACTIVE("background"),
    RT_ARG_INACTIVE("white-background"),
    RT_ARG_OVERRIDE_NULL
};

static const struct rt_arg_option_override rtxray_overrides[] = {
    RT_ARG_HELP_OVERRIDE("output", "file",
	"Write the pseudo X-ray image to this file"),
    RT_ARG_OVERRIDE("ambient", "contrast", "contrast", "factor",
	"Set the contrast boost (default 2.0; values above 1 may clip)"),
    RT_ARG_OVERRIDE("light-model", "output-mode", "output-mode", "mode",
	"Select 0 for line-buffered grayscale or 1 for double path lengths"),
    RT_ARG_INACTIVE("background"),
    RT_ARG_INACTIVE("white-background"),
    RT_ARG_OVERRIDE_NULL
};

static const struct rt_arg_option_override rtdepth_overrides[] = {
    RT_ARG_HELP_OVERRIDE("output", "file",
	"Write the grayscale depth image to this file"),
    RT_ARG_INACTIVE("background"),
    RT_ARG_INACTIVE("white-background"),
    RT_ARG_OVERRIDE_NULL
};

static const struct rt_arg_profile rt_arg_profiles[] = {
    {"rt", "Raytrace a BRL-CAD model", NULL, rt_renderer_options},
    {"rtarea", "Compute exposed and presented surface areas", rtarea_overrides, rtarea_options},
    {"rtcheck", "Detect and plot overlapping geometry", rtcheck_overrides, NULL},
    {"rtedge", "Render an edge image", rtedge_overrides, rtedge_options},
    {"rtg3", "Write GIFT-3 shotline data", rtg3_overrides, NULL},
    {"rthide", "Write hidden lines as UNIX plot data", rthide_overrides, rthide_options},
    {"rtsil", "Render a binary silhouette image", rtsil_overrides, rtsil_options},
    {"rtweight", "Calculate mass, volume, and centroid", rtweight_overrides, rtweight_options},
    {"rtxray", "Render a pseudo X-ray image", rtxray_overrides, rtxray_options},
    {"rtdepth", "Render a grayscale depth image", rtdepth_overrides, rtdepth_options},
    {"remrt", "Distribute raytracing across network workers", NULL, rt_renderer_options},
    {NULL, NULL, NULL, NULL}
};

struct rt_arg_schema_instance {
    struct bu_arg_schema schema;
    struct bu_arg_presentation presentation;
    struct bu_arg_option *options;
    struct bu_arg_help_group *groups;
    struct bu_arg_option_visibility *visibility;
    struct bu_vls name;
};

static const struct rt_arg_profile *
rt_arg_profile_find(const char *program)
{
    size_t i;

    if (!program)
	return NULL;
    for (i = 0; rt_arg_profiles[i].program; i++) {
	if (BU_STR_EQUAL(program, rt_arg_profiles[i].program))
	    return &rt_arg_profiles[i];
    }
    return NULL;
}

static const struct rt_arg_option_override *
rt_arg_profile_override(const struct rt_arg_profile *profile,
	const char *option)
{
    size_t i;

    if (!profile || !profile->overrides || !option)
	return NULL;
    for (i = 0; profile->overrides[i].option; i++)
	if (BU_STR_EQUAL(option, profile->overrides[i].option))
	    return &profile->overrides[i];
    return NULL;
}

static int
rt_arg_profile_option_active(const struct rt_arg_profile *profile,
	const char *option)
{
    const struct rt_arg_option_override *override;
    size_t i;

    if (!profile || !option)
	return 1;
    override = rt_arg_profile_override(profile, option);
    if (override && override->enabled == 0)
	return 0;
    for (i = 0; rt_specialized_options[i]; i++) {
	if (BU_STR_EQUAL(option, rt_specialized_options[i]))
	    break;
    }
    if (!rt_specialized_options[i])
	return 1;
    if (!profile->active_specialized_options)
	return 0;
    for (i = 0; profile->active_specialized_options[i]; i++)
	if (BU_STR_EQUAL(option, profile->active_specialized_options[i]))
	    return 1;
    return 0;
}

static const char *
rt_arg_profile_canonical(const struct rt_arg_profile *profile,
	const char *canonical)
{
    const struct rt_arg_option_override *override;

    override = rt_arg_profile_override(profile, canonical);
    return override && override->canonical ? override->canonical : canonical;
}

static size_t
rt_arg_option_index(const char *canonical, size_t option_count)
{
    size_t i;

    for (i = 0; i < option_count; i++) {
	if (!rt_options[i].alias_of && BU_STR_EQUAL(
		bu_arg_option_canonical(&rt_options[i]), canonical))
	    return i;
    }
    return option_count;
}

static void
rt_arg_schema_instance_init(struct rt_arg_schema_instance *instance)
{
    const struct rt_arg_profile *profile;
    size_t base_group_count = 0;
    size_t base_option_count = 0;
    size_t base_visibility_count = 0;
    size_t group_count = 0;
    size_t option_count = 0;
    size_t visibility_count = 0;
    size_t i;

    memset(instance, 0, sizeof(*instance));
    bu_vls_init(&instance->name);
    instance->schema = rt_schema;
    instance->presentation = rt_presentation;

    if (bu_path_component(&instance->name, bu_getprogname(),
	    BU_PATH_BASENAME_EXTLESS) && bu_vls_strlen(&instance->name) > 0)
	instance->schema.name = bu_vls_cstr(&instance->name);
    profile = rt_arg_profile_find(instance->schema.name);
    if (profile && profile->help)
	instance->schema.help = profile->help;

    while (bu_arg_option_is_valid(&rt_options[base_option_count]))
	base_option_count++;
    instance->options = (struct bu_arg_option *)bu_calloc(
	base_option_count + 1, sizeof(struct bu_arg_option),
	"RT argument options");
    for (i = 0; i < base_option_count; i++) {
	const char *canonical = rt_options[i].alias_of ? rt_options[i].alias_of :
	    bu_arg_option_canonical(&rt_options[i]);
	if (!rt_arg_profile_option_active(profile, canonical))
	    continue;
	instance->options[option_count++] = rt_options[i];
    }

    if (profile && profile->overrides) {
	for (i = 0; profile->overrides[i].option; i++) {
	    const struct rt_arg_option_override *override = &profile->overrides[i];
	    size_t oi;

	    for (oi = 0; oi < option_count; oi++) {
		struct bu_arg_option *option = &instance->options[oi];
		if (option->alias_of || !BU_STR_EQUAL(
			bu_arg_option_canonical(option), override->option))
		    continue;
		if (override->canonical)
		    option->canonical = override->canonical;
		if (override->longopt)
		    option->longopt = override->longopt;
		if (override->argument)
		    option->argument = override->argument;
		if (override->help)
		    option->help = override->help;
		break;
	    }
	}
    }

    while (rt_help_groups[base_group_count].name)
	base_group_count++;
    instance->groups = (struct bu_arg_help_group *)bu_calloc(
	base_group_count + 1, sizeof(struct bu_arg_help_group),
	"RT argument groups");
    for (i = 0; i < base_group_count; i++) {
	size_t oi = rt_arg_option_index(rt_help_groups[i].first_option,
	    base_option_count);
	size_t end = i + 1 < base_group_count ?
	    rt_arg_option_index(rt_help_groups[i + 1].first_option,
		base_option_count) : base_option_count;

	for (; oi < end; oi++) {
	    const char *canonical;
	    if (rt_options[oi].alias_of)
		continue;
	    canonical = bu_arg_option_canonical(&rt_options[oi]);
	    if (!rt_arg_profile_option_active(profile, canonical))
		continue;
	    instance->groups[group_count] = rt_help_groups[i];
	    instance->groups[group_count].first_option =
		rt_arg_profile_canonical(profile, canonical);
	    group_count++;
	    break;
	}
    }

    while (rt_option_visibility[base_visibility_count].option)
	base_visibility_count++;
    instance->visibility = (struct bu_arg_option_visibility *)bu_calloc(
	base_visibility_count + 1, sizeof(struct bu_arg_option_visibility),
	"RT argument visibility");
    for (i = 0; i < base_visibility_count; i++) {
	if (!rt_arg_profile_option_active(profile,
		rt_option_visibility[i].option))
	    continue;
	instance->visibility[visibility_count] = rt_option_visibility[i];
	instance->visibility[visibility_count].option =
	    rt_arg_profile_canonical(profile, rt_option_visibility[i].option);
	visibility_count++;
    }

    instance->presentation.groups = instance->groups;
    instance->presentation.option_visibility = instance->visibility;
    instance->schema.options = instance->options;
    instance->schema.presentation = &instance->presentation;
}

static void
rt_arg_schema_instance_free(struct rt_arg_schema_instance *instance)
{
    bu_free(instance->visibility, "RT argument visibility");
    bu_free(instance->groups, "RT argument groups");
    bu_free(instance->options, "RT argument options");
    bu_vls_free(&instance->name);
}


int
rt_arg_introspect(struct bu_vls *output, int argc, const char * const *argv)
{
    struct rt_arg_schema_instance instance;
    struct bu_arg_grammar grammar;
    int ret;

    rt_arg_schema_instance_init(&instance);
    grammar.schema = &instance.schema;
    grammar.tree = NULL;
    grammar.forms = NULL;
    ret = bu_arg_introspect(output, &grammar, argc, argv);
    rt_arg_schema_instance_free(&instance);
    return ret;
}


char *
rt_arg_help(const char *invocation)
{
    struct rt_arg_schema_instance instance;
    char *help;

    rt_arg_schema_instance_init(&instance);
    help = bu_arg_schema_help_mode(&instance.schema, invocation,
	want_help > 1 ? BU_ARG_HELP_EXTENDED : BU_ARG_HELP_DEFAULT);
    rt_arg_schema_instance_free(&instance);
    return help;
}


int
get_args(int argc, const char *argv[])
{
    char *env_str;
    int operand_index;
    int i;
    struct bu_vls msgs = BU_VLS_INIT_ZERO;
    const char **opt_argv = NULL;
    struct rt_arg_schema_instance instance;
    struct rt_arg_state args = {0};

    /* Reset per-call state (supports re-entrant calls from cm_opt in do.c) */
    want_help = 0;
    bu_optind = 1; /* restore compat: callers read bu_optind after return */

    if (argc < 2) {
	/* Nothing to parse; leave bu_optind at 1 (== argc for argc==1) */
	bu_optind = argc;
	return 1;
    }

    args.eye_backoff = eye_backoff;
    args.incremental = incr_mode;
    args.top_down = top_down;
    args.stereo = stereo;
    args.use_air = use_air;
    args.opencl = opencl_mode;
    args.animation_file = animation_file;
    args.density_file = densityfile;
    args.start_frame = desiredframe;
    args.end_frame = finalframe;

    opt_argv = (const char **)bu_malloc((size_t)(argc - 1) * sizeof(const char *),
	"rt argument copy");
    for (i = 0; i < argc - 1; i++)
	opt_argv[i] = argv[i + 1];

    rt_arg_schema_instance_init(&instance);
    operand_index = bu_arg_schema_parse(&instance.schema, &args, &msgs,
	argc - 1, opt_argv);
    if (bu_vls_strlen(&msgs) > 0)
	bu_log("%s", bu_vls_cstr(&msgs));
    bu_vls_free(&msgs);

    if (operand_index < 0) {
	bu_free(opt_argv, "rt argument copy");
	rt_arg_schema_instance_free(&instance);
	return -1;
    }

    eye_backoff = args.eye_backoff;
    incr_mode = args.incremental;
    top_down = args.top_down;
    stereo = args.stereo;
    use_air = args.use_air;
    opencl_mode = args.opencl;
    animation_file = args.animation_file;
    densityfile = args.density_file;
    desiredframe = args.start_frame;
    finalframe = args.end_frame;
    want_help = args.help;

    /* Help requested */
    if (want_help) {
	bu_free(opt_argv, "rt argument copy");
	rt_arg_schema_instance_free(&instance);
	return 0;
    }

    /* Restore bu_optind to the position of model.g in the original argv.
     *
     * BU_ARG does not copy strings; the pointers in opt_argv[] are the same
     * pointers as in the original argv[].  Find the first operand in the
     * original argv by pointer identity. */
    if (operand_index < argc - 1) {
	for (bu_optind = 1; bu_optind < argc; bu_optind++) {
	    if (argv[bu_optind] == opt_argv[operand_index])
		break;
	}
    } else {
	bu_optind = argc; /* all tokens were options */
    }

    bu_free(opt_argv, "rt argument copy");
    rt_arg_schema_instance_free(&instance);

    /* Sanity checks */
    if (aspect <= 0.0)
	aspect = 1.0;

    /* Propagate debug flags for backward compatibility */
    if (RT_G_DEBUG || OPTICAL_DEBUG || nmg_debug)
	bu_debug |= BU_DEBUG_COREDUMP;
    if (RT_G_DEBUG & RT_DEBUG_PARALLEL)
	bu_debug |= BU_DEBUG_PARALLEL;
    if (RT_G_DEBUG & RT_DEBUG_MATH)
	bu_debug |= BU_DEBUG_MATH;

    /* TODO: add options instead of reading from ENV */
    env_str = getenv("LIBRT_RAND_MODE");
    if (env_str != NULL && atoi(env_str) == 1) {
	random_mode = 1;
	bu_log("random mode\n");
    }
    /* TODO: Read from command line */
    /* Read from ENV if we're going to use the experimental mode */
    env_str = getenv("LIBRT_EXP_MODE");
    if (env_str != NULL && atoi(env_str) == 1) {
	full_incr_mode = 1;
	full_incr_nsamples = 10;
	bu_log("multi-sample mode\n");
    }

    return 1; /* OK */
}


void
color_hook(const struct bu_structparse *sp, const char *name, void *base, const char *value, void *UNUSED(data))
{
    struct bu_color color = BU_COLOR_INIT_ZERO;

    BU_CK_STRUCTPARSE(sp);

    if (!sp || !name || !value || sp->sp_count != 3 || bu_strcmp("%f", sp->sp_fmt))
	bu_bomb("color_hook(): invalid arguments");

    if (!bu_color_from_str(&color, value)) {
	bu_log("ERROR: invalid color string: '%s'\n", value);
	VSETALL(color.buc_rgb, 0.0);
    }

    VMOVE((fastf_t *)((char *)base + sp->sp_offset), color.buc_rgb);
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
