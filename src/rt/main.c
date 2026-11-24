/*                          M A I N . C
 * BRL-CAD
 *
 * Copyright (c) 1985-2026 United States Government as represented by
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
/** @file rt/main.c
 *
 * Ray Tracing User Interface (RTUIF) main program, using LIBRT
 * library.
 *
 * Invoked by MGED for quick pictures.
 * Is linked with each of several "back ends":
 *	view.c, viewpp.c, viewray.c, viewcheck.c, etc.
 * to produce different executable programs:
 *	rt, rtpp, rtray, rtcheck, etc.
 *
 */

#include "common.h"

#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>

#ifdef MPI_ENABLED
#  include <mpi.h>
#endif

#include "bio.h"

#include "bu/app.h"
#include "bu/bitv.h"
#include "bu/debug.h"
#include "bu/endian.h"
#include "bu/getopt.h"
#include "bu/interrupt.h"
#include "bu/log.h"
#include "bu/malloc.h"
#include "bu/parallel.h"
#include "bu/ptbl.h"
#include "bu/version.h"
#include "bu/vls.h"
#include "vmath.h"
#include "raytrace.h"
#include "dm.h"
#include "pkg.h"

/* private */
#include "./rtuif.h"
#include "./ext.h"
#include "brlcad_ident.h"

__BEGIN_DECLS
extern void application_init(void);
__END_DECLS

extern const char title[];


/***** Variables shared with viewing model *** */
struct fb	*fbp = FB_NULL;	/* Framebuffer handle */
FILE		*outfp = NULL;		/* optional pixel output file */
struct icv_image *bif = NULL;

/***** end of sharing with viewing model *****/


/***** variables shared with worker() ******/
struct application APP;
int		report_progress;	/* !0 = user wants progress report */
/***** end variables shared with worker() *****/


/***** variables shared with do.c *****/
size_t		n_malloc;		/* Totals at last check */
size_t		n_free;
size_t		n_realloc;
/***** end variables shared with do.c *****/




void
siginfo_handler(int UNUSED(arg))
{
    report_progress = 1;
#ifdef SIGUSR1
    (void)signal(SIGUSR1, siginfo_handler);
#endif
#ifdef SIGINFO
    (void)signal(SIGINFO, siginfo_handler);
#endif
}


void
memory_summary(void)
{
    if (rt_verbosity & VERBOSE_STATS) {
	size_t mdelta = bu_n_malloc - n_malloc;
	size_t fdelta = bu_n_free - n_free;
	bu_log("Additional #malloc=%zu, #free=%zu, #realloc=%zu (%zu retained)\n",
	       mdelta,
	       fdelta,
	       bu_n_realloc - n_realloc,
	       mdelta - fdelta);
    }
    n_malloc = bu_n_malloc;
    n_free = bu_n_free;
    n_realloc = bu_n_realloc;
}


int fb_setup(void) {
    /* Framebuffer is desired */
    static const char disk_file_interface[] = "Disk File Interface";
    static const size_t minimum_framebuffer_dimension = 512;
    static const int framebuffer_open_error = 12;
    size_t xx, yy;
    int zoom;
    const char *ipc_addr = getenv(PKG_ADDR_ENVVAR);
    int inherited_ipc = ipc_addr && ipc_addr[0] != '\0';

    /* make sure width/height are set via -g/-G */
    grid_sync_dimensions(viewsize);

    bu_semaphore_acquire(BU_SEM_SYSCALL);
    fbp = fb_open(framebuffer, width, height);
    bu_semaphore_release(BU_SEM_SYSCALL);
    if (fbp == FB_NULL) {
	fprintf(stderr, "rt:  can't open frame buffer\n");
	return framebuffer_open_error;
    }

    bu_semaphore_acquire(BU_SEM_SYSCALL);
    /* Enlarge small interactive framebuffers so MGED-invoked postage
     * stamps remain visible.  Disk framebuffers intentionally ignore
     * window configuration and retain the requested image dimensions.
     */
    /* An inherited IPC endpoint is a one-shot connected channel, not an
     * address that can be reopened.  It also targets an existing embedded
     * framebuffer whose exact dimensions are intentional. */
    xx = width > minimum_framebuffer_dimension ? width : minimum_framebuffer_dimension;
    yy = height > minimum_framebuffer_dimension ? height : minimum_framebuffer_dimension;
    if (!inherited_ipc && ((size_t)fb_getwidth(fbp) < xx || (size_t)fb_getheight(fbp) < yy)) {
	(void)fb_configure_window(fbp, (int)xx, (int)yy);

	/* Some non-window framebuffers cannot be resized after opening.
	 * Reopen those with the historical minimum dimensions, while
	 * preserving exact dimensions for disk output.
	 */
	if (((size_t)fb_getwidth(fbp) < xx || (size_t)fb_getheight(fbp) < yy)
	    && !BU_STR_EQUAL(fb_gettype(fbp), disk_file_interface)
	    && !fb_is_remote_ipc(fbp)) {
	    (void)fb_close(fbp);
	    fbp = fb_open(framebuffer, xx, yy);
	    if (fbp == FB_NULL) {
		bu_semaphore_release(BU_SEM_SYSCALL);
		fprintf(stderr, "rt:  can't reopen frame buffer\n");
		return framebuffer_open_error;
	    }
	}
    }

    /* If fb came out smaller than requested, do less work */
    size_t fbwidth = (size_t)fb_getwidth(fbp);
    size_t fbheight = (size_t)fb_getheight(fbp);
    if (width > fbwidth)
	width = fbwidth;
    if (height > fbheight)
	height = fbheight;

    /* If fb is lots bigger (>= 2X), zoom up & center */
    if (width > 0 && height > 0) {
	zoom = fbwidth/width;
	if (fbheight/height < (size_t)zoom) {
	    zoom = fb_getheight(fbp)/height;
	}
	(void)fb_view(fbp, width/2, height/2, zoom, zoom);
    }
    bu_semaphore_release(BU_SEM_SYSCALL);

#ifdef USE_OPENCL
    clt_connect_fb(fbp);
#endif
    return 0;
}


static void
initialize_resources(size_t cnt, struct resource *resp, struct rt_i *rtip)
{
    if (!resp)
	return;

    /* Initialize all the per-CPU memory resources.  Number of
     * processors can change at runtime, so initialize all.
     */
    memset(resp, 0, sizeof(struct resource) * cnt);

    int i;
    for (i = 0; i < MAX_PSW; i++) {
	rt_init_resource(&resp[i], i, rtip);
    }
}


static void
initialize_option_defaults(void)
{
    /* GIFT defaults */
    azimuth = 35.0;
    elevation = 25.0;

    /* 40% ambient light */
    AmbientIntensity = 0.4;

    /* 0/0/1 background */
    background[0] = background[1] = 0.0;
    background[2] = 1.0/255.0; /* slightly non-black */

    /* Before option processing, get default number of processors */
    npsw = bu_avail_cpus();		/* Use all that are present */
    if (npsw > MAX_PSW)
	npsw = MAX_PSW;

}


#ifdef MPI_ENABLED
/* MPI atexit() handler */
static void mpi_exit_func(void)
{
    MPI_Finalize();
}
#endif


int main(int argc, char *argv[])
{
    int ret = 0;
    int need_fb = 0;
    int have_tree = 0;
    int no_tree_input = 0;
    int saw_cmd = 0;
    int stdin_is_tty = 0;
    struct rt_i *rtip = NULL;
    const char *title_file = NULL, *title_obj = NULL;	/* name of file and first object */
    char idbuf[2048] = {0};			/* First ID record info */
    struct bu_vls times = BU_VLS_INIT_ZERO;
    int i;
    int objs_free_argv = 0;
    struct bu_vls schema_output = BU_VLS_INIT_ZERO;

#ifdef MPI_ENABLED
    int size;
    int rank;
#endif

    bu_setprogname(argv[0]);

    setmode(fileno(stdin), O_BINARY);
    setmode(fileno(stdout), O_BINARY);
    setmode(fileno(stderr), O_BINARY);

    bu_setlinebuf(stdout);
    bu_setlinebuf(stderr);
    stdin_is_tty = isatty(fileno(stdin));

    i = rt_arg_introspect(&schema_output, argc - 1,
	(const char * const *)(argv + 1));
    if (i != 0) {
	bu_flog(i > 0 ? stdout : stderr, "%s", bu_vls_cstr(&schema_output));
	bu_vls_free(&schema_output);
	return i > 0 ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    bu_vls_free(&schema_output);

    /* establish defaults managed by option handling */
    initialize_option_defaults();

    /* global application context */
    RT_APPLICATION_INIT(&APP);

    /* Before option processing, do RTUIF app-specific init */
    application_init();

#ifdef MPI_ENABLED
    MPI_Init(&argc, &argv);
    atexit(&mpi_exit_func);
    MPI_Comm_size(MPI_COMM_WORLD, &size);
    MPI_Comm_rank(MPI_COMM_WORLD, &rank);
    fprintf(stderr, "MPI Rank: %d of %d\n", rank+1, size);
#endif

    /* Process command line options */
    i = get_args(argc, (const char **)argv);
    if (i < 0) {
	usage(argv[0], 0);
	return 1;
    } else if (i == 0) {
	char *help = rt_arg_help(argv[0]);
	if (help) {
	    bu_flog(stdout, "%s", help);
	    bu_free(help, "rt argument help");
	}
	return 0;
    }

    /* Identify the versions of the libraries we are using. */
    if (rt_verbosity & VERBOSE_LIBVERSIONS) {
	fprintf(stderr, "%s%s%s%s\n",
		brlcad_ident(title),
		rt_version(),
		bn_version(),
		bu_version()
	    );
    }
#if defined(DEBUG)
    fprintf(stderr, "Compile-time debug symbols are available\n");
#endif
#if defined(NO_BOMBING_MACROS) || defined(NO_MAGIC_CHECKING) || defined(NO_DEBUG_CHECKING)
    fprintf(stderr, "WARNING: Run-time debugging is disabled and may enhance performance\n");
#endif

    /* Identify what host we're running on */
    if (rt_verbosity & VERBOSE_LIBVERSIONS) {
	char hostname[512] = {0};
	if (bu_gethostname(hostname, sizeof(hostname)) >= 0)
	    fprintf(stderr, "Running on %s\n", hostname);
    }

    if (bu_optind >= argc) {
	fprintf(stderr, "%s:  BRL-CAD geometry database not specified\n", argv[0]);
	usage(argv[0], 0);
	return 1;
    }

    if (rpt_overlap)
	APP.a_logoverlap = ((void (*)(struct application *, const struct partition *, const struct bu_ptbl *, const struct partition *))0);
    else
	APP.a_logoverlap = rt_silent_logoverlap;

    /* If user gave no sizing info at all, use 512 as default */
    if (width <= 0 && cell_width <= 0)
	width = 512;
    if (height <= 0 && cell_height <= 0)
	height = 512;

    /* incremental mode requires height and width be square and a
     * power of 2
     */
    if (incr_mode) {
	size_t x = height;
	if (x < width)
	    x = width;
	incr_nlevel = 1;
	while ((size_t)(1ULL << incr_nlevel) < x)
	    incr_nlevel++;
	height = width = 1ULL << incr_nlevel;
	if (rt_verbosity & VERBOSE_INCREMENTAL) {
	    fprintf(stderr,
		    "incremental resolution, nlevels = %lu, width=%lu\n",
		    (unsigned long)incr_nlevel, (unsigned long)width);
	}
    }

    /* If user didn't provide an aspect ratio, use the image
     * dimensions if they've been set as a default.
     */
    if (width > 0.0 && height > 0.0 && aspect <= 0.0) {
	aspect = (fastf_t)width / (fastf_t)height;
    }

    /* figure out the viewsize so we can finalize grid dimensions */

    /* finalize the grid dimensions */
    grid_sync_dimensions(viewsize);

    if (sub_grid_mode) {
	/* check that we have a legal subgrid */
	if ((size_t)sub_xmax >= width || (size_t)sub_ymax >= height) {
	    fprintf(stderr, "rt: illegal values for subgrid %d, %d, %d, %d\n",
		    sub_xmin, sub_ymin, sub_xmax, sub_ymax);
	    fprintf(stderr, "\tFor a %lu X %lu image, the subgrid must be within 0, 0, %lu, %lu\n",
		    (unsigned long)width, (unsigned long)height,
		    (unsigned long)width-1, (unsigned long)height-1);

	    return 1;
	}
    }

    /* figure out number of CPU cores from what was specified */
    {
	size_t avail_cpus = bu_avail_cpus();

#ifndef PARALLEL
	npsw = 1;			/* force serial */
#endif

	/* Negative means "all but" #CPUs */
	if (npsw < 0) {
	    npsw += avail_cpus;
	    /* could still be negative */
	    if (npsw < 1)
		npsw = 1;
	}

	/* make sure #CPUs is in range */
	if (npsw > (ssize_t)avail_cpus) {
	    if (rt_verbosity & VERBOSE_STATS) {
		fprintf(stderr, "Specified %zd CPU cores, only %zu available.\n",
			npsw, avail_cpus);
	    }

	    if ((bu_debug | RT_G_DEBUG | optical_debug)) {
		if (rt_verbosity & VERBOSE_STATS) {
		    fprintf(stderr, "\tAllowing surplus CPU cores due to debug flag.\n");
		}
	    } else {
		npsw = avail_cpus;
	    }
	} else if (npsw > (ssize_t)MAX_PSW) {
	    if (rt_verbosity & VERBOSE_STATS) {
		fprintf(stderr, "Specified %zd CPU cores, out of range 1..%d",
			npsw, MAX_PSW);
	    }

	    if ((bu_debug | RT_G_DEBUG | optical_debug)) {
		if (rt_verbosity & VERBOSE_STATS) {
		    fprintf(stderr, "\tAllowing surplus CPU cores due to debug flag.\n");
		}
	    } else {
		npsw = avail_cpus;
	    }
	} else if (npsw < 1) {
	    npsw = avail_cpus;
	}

	rtg_parallel = (npsw == 1) ? 0 : 1;
	if (rt_verbosity & VERBOSE_MULTICPU)
	    fprintf(stderr, "Planning to run with %zd processor(s)\n", npsw);
    }

    /*
     * Do not use bu_log() or bu_malloc() before this point!
     */

    if (bu_debug) {
	bu_printb("libbu bu_debug", bu_debug, BU_DEBUG_FORMAT);
	bu_log("\n");
    }

    if (RT_G_DEBUG) {
	bu_printb("librt rt_debug", rt_debug, RT_DEBUG_FORMAT);
	bu_log("\n");
    }
    if (optical_debug) {
	bu_printb("rt optical_debug", optical_debug, OPTICAL_DEBUG_FORMAT);
	bu_log("\n");
    }

    title_file = argv[bu_optind];
    title_obj = argv[bu_optind+1];
    if (!objv) {
	objc = argc - bu_optind - 1;
	if (objc) {
	    objv = (char **)&(argv[bu_optind+1]);
	} else {
	    /* No objects in either input file or argv - try getting
	     * objs from command processing.  Initialize the table.
	     */
	    BU_GET(cmd_objs, struct bu_ptbl);
	    bu_ptbl_init(cmd_objs, 8, "initialize cmdobjs table");
	}
    } else {
	objs_free_argv = 1;
    }

#ifdef USE_OPENCL
    if (opencl_mode) {
	struct bu_vls str = BU_VLS_INIT_ZERO;

	bu_vls_strcat(&str, "\ncompiling OpenCL programs... ");
	bu_log("%s\n", bu_vls_addr(&str));
	bu_vls_free(&str);

	rt_prep_timer();

	clt_init();

	(void)rt_get_timer(&times, NULL);
	if (rt_verbosity & VERBOSE_STATS)
	    bu_log("OCLINIT: %s\n", bu_vls_addr(&times));
	bu_vls_free(&times);
    }
#endif

    /* Echo back the command line arguments as given, in 3 Tcl
     * commands.
     */
    if (rt_verbosity & VERBOSE_MODELTITLE) {
	struct bu_vls str = BU_VLS_INIT_ZERO;

	bu_vls_from_argv(&str, bu_optind, (const char **)argv);
	bu_vls_strcat(&str, "\n");
	bu_vls_printf(&str, "opendb %s;\n", title_file);

	if (objc) {
	    bu_vls_strcat(&str, "tree ");

	    /* arbitrarily limit number of command-line objects being
	     * echo'd back for log printing, followed by ellipses.
	     */
	    bu_vls_from_argv(&str,
			     objc <= 16 ? objc : 16,
			     (const char **)objv);
	    if (objc > 16)
		bu_vls_strcat(&str, " ...");
	    else
		bu_vls_putc(&str, ';');
	}

	bu_log("%s\n", bu_vls_addr(&str));
	bu_vls_free(&str);
    }

    /* Build directory of GED database */
    rt_prep_timer();
    rtip = rt_dirbuild(title_file, idbuf, sizeof(idbuf));
    if (rtip == RTI_NULL) {
	bu_log("rt:  rt_dirbuild(%s) failure\n", title_file);
	return 2;
    }
    APP.a_rt_i = rtip;

    (void)rt_get_timer(&times, NULL);
    if (rt_verbosity & VERBOSE_MODELTITLE)
	bu_log("db title:  %s\n", idbuf);
    if (rt_verbosity & VERBOSE_STATS)
	bu_log("DIRBUILD: %s\n", bu_vls_addr(&times));
    bu_vls_free(&times);
    memory_summary();

    if (animation_file && rt_load_animation(rtip, animation_file) != 0) {
	ret = 1;
	goto rt_cleanup;
    }

    /* Copy values from command line options into rtip */
    APP.a_rt_i->rti_space_partition = space_partition;
    APP.a_rt_i->useair = use_air;
    APP.a_rt_i->rti_save_overlaps = save_overlaps;
    if (rt_dist_tol > 0) {
	APP.a_rt_i->rti_tol.dist = rt_dist_tol;
	APP.a_rt_i->rti_tol.dist_sq = rt_dist_tol * rt_dist_tol;
    }
    if (rt_perp_tol > 0) {
	APP.a_rt_i->rti_tol.perp = rt_perp_tol;
	APP.a_rt_i->rti_tol.para = 1 - rt_perp_tol;
    }
    if (rt_verbosity & VERBOSE_TOLERANCE)
	rt_pr_tol(&APP.a_rt_i->rti_tol);

    /* before view_init */
    if (outputfile && BU_STR_EQUAL(outputfile, "-"))
	outputfile = (char *)0;

    /* per-CPU preparation */
    initialize_resources(sizeof(resource) / sizeof(struct resource), resource, rtip);
    memory_summary();

#ifdef SIGUSR1
    (void)signal(SIGUSR1, siginfo_handler);
#endif
#ifdef SIGINFO
    (void)signal(SIGINFO, siginfo_handler);
#endif

    /* First, see if we're handling old style processing of the -M flag. */
    if (matflag && !stdin_is_tty) {
	int oret = old_way(stdin);
	if (oret < 0) {
	    bu_log("%s: no objects specified -- raytrace aborted\n", argv[0]);
	    usage(argv[0], 0);
	    ret = 1;
	}
	/* If oret, old way either worked or failed.  Either way, we're done. */
	if (oret) {
	    goto rt_cleanup;
	}
    }

    if (!matflag) {
	if (objv) {
	    have_tree = def_tree(APP.a_rt_i, &title_obj);
	} else if (stdin_is_tty) {
	    have_tree = def_tree(APP.a_rt_i, &title_obj);
	    no_tree_input = have_tree ? 0 : 1;
	} else {
	    int c = fgetc(stdin);

	    if (c == EOF) {
		have_tree = def_tree(APP.a_rt_i, &title_obj);
		no_tree_input = have_tree ? 0 : 1;
	    } else {
		if (ungetc(c, stdin) != c)
		    bu_exit(EXIT_FAILURE, "rt: unable to restore command input stream\n");
	    }
	}
    }

    if (have_tree) {
	int frame_retval;

	/*
	 * Initialize application.
	 * Note that width & height may not have been set yet,
	 * since they may change from frame to frame.
	 */
	need_fb = view_init(&APP, (char *)title_file, (char *)title_obj, outputfile != (char *)0, framebuffer != (char *)0);
	if ((outputfile == (char *)0) && !need_fb) {
	    /* If not going to framebuffer, or to a file, then use stdout */
	    if (outfp == NULL) outfp = stdout;
	    /* output_is_binary is changed by view_init, as appropriate */
	    if (output_is_binary && isatty(fileno(outfp))) {
		fprintf(stderr, "rt:  attempting to send binary output to terminal, aborting\n");
		return 14;
	    }
	}

	do_view_finalize(azimuth, elevation);

	if (need_fb != 0 && !fbp) {
	    int fb_status = fb_setup();
	    if (fb_status) {
		return fb_status;
	    }
	}

	frame_retval = do_frame(curframe);
	if (frame_retval != 0) {
	    /* Release the framebuffer, if any */
	    if (fbp != FB_NULL) {
		fb_close(fbp);
	    }
	    ret = 1;
	    goto rt_cleanup;
	}
    } else {
	register char *buf;
	register int nret;

	if (!matflag && no_tree_input) {
	    fprintf(stderr, "rt: specify an object on the command line or provide a valid rt command stream on stdin.\n");
	    ret = 1;
	    goto rt_cleanup;
	}

	/*
	 * Initialize application.
	 * Note that width & height may not have been set yet,
	 * since they may change from frame to frame.
	 */
	need_fb = view_init(&APP, (char *)title_file, (char *)title_obj, outputfile != (char *)0, framebuffer != (char *)0);
	if ((outputfile == (char *)0) && !need_fb) {
	    /* If not going to framebuffer, or to a file, then use stdout */
	    if (outfp == NULL) outfp = stdout;
	    /* output_is_binary is changed by view_init, as appropriate */
	    if (output_is_binary && isatty(fileno(outfp))) {
		fprintf(stderr, "rt:  attempting to send binary output to terminal, aborting\n");
		return 14;
	    }
	}

	/*
	 * New way - command driven.
	 * Process sequence of input commands.
	 * All the work happens in the functions
	 * called by rt_do_cmd().
	 */

	if (!matflag && stdin_is_tty) {
	    fprintf(stderr, "Additional commands needed - cannot complete raytrace\n");
	    ret = 1;
	    goto rt_cleanup;
	}

	while ((buf = rt_read_cmd(stdin)) != (char *)0) {
	    saw_cmd = 1;
	    int is_end_cmd = 0;
	    int is_multiview_cmd = 0;
	    if (OPTICAL_DEBUG&OPTICAL_DEBUG_PARSE) {
		fprintf(stderr, "cmd: %s\n", buf);
	    }

	    /* Right now, the framebuffer setup blocks processing of
	     * stdin.  Consequently when rt is being run as a
	     * subprocess by libged the stdin pipe can get full on
	     * some platforms, which in turn results in everything
	     * hanging while the calling program waits for rt to
	     * process stdin before continuing to write down the pipe
	     * and rt waits for fbserv info along the libpkg channel
	     * before getting to the logic for processing stdin.
	     * Postpone fb setup until we're ready to render something
	     * to avoid backing up stdin's pipe.
	     */
	    is_end_cmd = !bu_strncmp(buf, "end", sizeof("end"));
	    is_multiview_cmd = !bu_strncmp(buf, "multiview", sizeof("multiview"));
	    if (is_end_cmd || is_multiview_cmd) {
		if (need_fb != 0 && !fbp) {
		    int fb_status = fb_setup();
		    if (fb_status) {
			return fb_status;
		    }
		}
	    }

	    nret = rt_do_cmd(APP.a_rt_i, buf, rt_do_tab);
	    bu_free(buf, "rt_read_cmd command buffer");
	    if (nret < 0) {
		if ((is_end_cmd || is_multiview_cmd) && APP.a_rt_i &&
		    BU_LIST_IS_EMPTY(&APP.a_rt_i->HeadRegion) &&
		    APP.a_rt_i->stats.rti_nrays == 0) {
		    fprintf(stderr, "rt: no objects were loaded. Specify an object on the command line or provide a valid rt command stream on stdin.\n");
		}
		if (!is_multiview_cmd || !APP.a_rt_i || APP.a_rt_i->stats.rti_nrays == 0) {
		    ret = 1;
		}
		break;
	    }
	}
	if (!matflag && !saw_cmd && BU_LIST_IS_EMPTY(&APP.a_rt_i->HeadRegion)) {
	    fprintf(stderr, "rt: no objects were loaded. Specify an object on the command line or provide a valid rt command stream on stdin.\n");
	    ret = 1;
	    goto rt_cleanup;
	}
	if (curframe < desiredframe) {
	    fprintf(stderr,
		    "rt:  Desired frame %d not reached, last was %d\n",
		    desiredframe, curframe);
	}
    }

    /* Release the framebuffer, if any */
    if (fbp != FB_NULL) {
	fb_close(fbp);
    }

rt_cleanup:
    /* Clean up objv memory, if necessary */
    if (objs_free_argv) {
	for (i = 0; i < objc; i++) {
	    bu_free(objv[i], "objv entry");
	}
	bu_free(objv, "objv array");
    }

    if (cmd_objs) {
	for (i = 0; i < (int)BU_PTBL_LEN(cmd_objs); i++) {
	    char *ostr = (char *)BU_PTBL_GET(cmd_objs, i);
	    bu_free(ostr, "object string");
	}
	bu_ptbl_free(cmd_objs);
	BU_PUT(cmd_objs, struct bu_ptbl);
    }

    /* Release the ray-tracer instance */
    if (APP.a_rt_i)
	view_cleanup(APP.a_rt_i);
    rt_i_destroy(APP.a_rt_i);
    APP.a_rt_i = NULL;

    return ret;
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
