/*                       N I R T . C P P
 * BRL-CAD
 *
 * Copyright (c) 1988-2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This library is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */
/** @addtogroup libged */
/** @{ */
/** @file libged/nirt.cpp
 *
 * Routines to interface to nirt.
 *
 * This code was imported from the RTUIF and modified to work as part
 * of the drawable geometry object.
 *
 */
/** @} */

#include "common.h"

#include <string>
#include <fstream>

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <math.h>

#include "bio.h"

#ifdef HAVE_SYS_TYPES_H
#  include <sys/types.h>
#endif
#include "bresource.h"

#include "bn.h"
#include "bu/app.h"
#include "bu/cmd.h"
#include "bu/file.h"
#include "bu/interrupt.h"
#include "bu/snooze.h"
#include "bu/datetime.h"
#include "bu/process.h"
#include "vmath.h"
#include "../../nirt/nirt_private.h"

#include "../qray.h"
#include "../ged_private.h"

static void
dl_set_wflag(struct bu_list *hdlp, int wflag)
{
    struct display_list *gdlp;
    struct display_list *next_gdlp;
    struct bv_scene_obj *sp;
    /* calculate the bounding for of all solids being displayed */
    gdlp = BU_LIST_NEXT(display_list, hdlp);
    while (BU_LIST_NOT_HEAD(gdlp, hdlp)) {
	next_gdlp = BU_LIST_PNEXT(display_list, gdlp);

	for (BU_LIST_FOR(sp, bv_scene_obj, &gdlp->dl_head_scene_obj)) {
	    sp->s_old.s_wflag = wflag;
	}

	gdlp = next_gdlp;
    }
}

struct nirt_info {
    struct nirt_cli_opt_vals *nv;
    struct bu_process *p;
    FILE *fp_in;
    struct bu_vls setup;
    struct bu_vls script;
};

struct ged_nirt_process {
    struct ged *gedp;
    struct db_i *dbip;
    struct ged_subprocess *subprocess;
    FILE *input;
    FILE *output;
    unsigned long long request_id;
    int invalidated;
};

static void nirt_process_database_changed(struct db_i *, struct directory *,
	int, void *);

static void
nirt_process_destroy(void *data)
{
    struct ged_nirt_process *session = (struct ged_nirt_process *)data;
    if (!session)
	return;

    if (session->dbip)
	(void)db_rm_changed_clbk(session->dbip, nirt_process_database_changed, session);

    if (session->subprocess) {
	struct ged_subprocess *subprocess = session->subprocess;
	if (subprocess->p) {
	    bu_process_file_close(subprocess->p, BU_PROCESS_STDIN);
	    if (!subprocess->aborted && bu_process_alive(subprocess->p)) {
		(void)bu_process_terminate(subprocess->p);
		subprocess->aborted = 1;
	    }
	    (void)bu_process_wait_n(&subprocess->p, 0);
	}
	bu_ptbl_rm(&session->gedp->ged_subp, (long *)subprocess);
	BU_PUT(subprocess, struct ged_subprocess);
    }

    Ged_Internal *internal = session->gedp->i->i;
    if (internal->nirt_process == session) {
	internal->nirt_process = nullptr;
	internal->nirt_process_destroy = nullptr;
    }
    BU_PUT(session, struct ged_nirt_process);
}

static void
nirt_process_database_changed(struct db_i *, struct directory *, int, void *data)
{
    struct ged_nirt_process *session = (struct ged_nirt_process *)data;
    if (!session || session->invalidated)
	return;
    session->invalidated = 1;
    if (session->subprocess && session->subprocess->p) {
	struct ged_subprocess *subprocess = session->subprocess;
	(void)bu_process_terminate(subprocess->p);
	subprocess->aborted = 1;
	(void)bu_process_wait_n(&subprocess->p, 0);
	bu_ptbl_rm(&session->gedp->ged_subp, (long *)subprocess);
	BU_PUT(subprocess, struct ged_subprocess);
	session->subprocess = NULL;
	session->input = NULL;
	session->output = NULL;
    }
}

static struct ged_nirt_process *
nirt_process_get(struct ged *gedp, const char *executable)
{
    Ged_Internal *internal = gedp->i->i;
    struct ged_nirt_process *session =
	(struct ged_nirt_process *)internal->nirt_process;
    if (session && (session->invalidated || session->dbip != gedp->dbip ||
	    !session->subprocess || session->subprocess->aborted ||
	    !bu_process_alive(session->subprocess->p))) {
	nirt_process_destroy(session);
	session = NULL;
    }
    if (session)
	return session;

    const char *command[] = {
	executable, "--ged-server", gedp->dbip->dbi_filename, NULL
    };
    struct bu_process *process = NULL;
    bu_process_create(&process, command, BU_PROCESS_HIDE_WINDOW);
    if (!process || bu_process_pid(process) == -1) {
	if (process)
	    (void)bu_process_wait_n(&process, 0);
	return NULL;
    }

    BU_GET(session, struct ged_nirt_process);
    session->gedp = gedp;
    session->dbip = gedp->dbip;
    session->input = bu_process_file_open(process, BU_PROCESS_STDIN);
    session->output = bu_process_file_open(process, BU_PROCESS_STDOUT);
    session->request_id = 0;
    session->invalidated = 0;
    if (session->input)
	(void)setmode(fileno(session->input), O_BINARY);
    if (session->output)
	(void)setmode(fileno(session->output), O_BINARY);

    BU_GET(session->subprocess, struct ged_subprocess);
    session->subprocess->magic = GED_CMD_MAGIC;
    session->subprocess->p = process;
    session->subprocess->chan = NULL;
    session->subprocess->aborted = 0;
    session->subprocess->gedp = gedp;
    session->subprocess->end_clbk = NULL;
    session->subprocess->end_clbk_data = NULL;
    session->subprocess->stdin_active = 0;
    session->subprocess->stdout_active = 0;
    session->subprocess->stderr_active = 0;

    if (!session->input || !session->output ||
	    db_add_changed_clbk(session->dbip, nirt_process_database_changed,
		session) != 0) {
	nirt_process_destroy(session);
	return NULL;
    }

    bu_ptbl_ins(&gedp->ged_subp, (long *)session->subprocess);
    internal->nirt_process = session;
    internal->nirt_process_destroy = nirt_process_destroy;
    return session;
}

static bool
nirt_process_read(FILE *stream, void *data, size_t length)
{
    unsigned char *bytes = (unsigned char *)data;
    while (length) {
	size_t count = fread(bytes, 1, length, stream);
	if (!count)
	    return false;
	bytes += count;
	length -= count;
    }
    return true;
}

static int
nirt_process_request(struct ged *gedp, struct ged_nirt_process *session,
	const std::vector<std::string> &objects, const struct bu_vls *setup,
	const struct bu_vls *script)
{
    unsigned long long request_id = ++session->request_id;
    size_t setup_length = bu_vls_strlen(setup);
    size_t script_length = bu_vls_strlen(script);
    fprintf(session->input, NIRT_SERVER_PROTOCOL " %llu %zu %zu %zu\n",
	    request_id, objects.size(), setup_length, script_length);
    for (const std::string &object : objects) {
	fprintf(session->input, "%zu\n", object.size());
	if (!object.empty())
	    fwrite(object.data(), 1, object.size(), session->input);
    }
    if (setup_length)
	fwrite(bu_vls_cstr(setup), 1, setup_length, session->input);
    if (script_length)
	fwrite(bu_vls_cstr(script), 1, script_length, session->input);
    if (fflush(session->input) != 0)
	return BRLCAD_ERROR;

    struct bu_vls header = BU_VLS_INIT_ZERO;
    if (!bu_vls_gets(&header, session->output)) {
	char error_buffer[RT_MAXLINE];
	int count = bu_process_read_n(session->subprocess->p,
		BU_PROCESS_STDERR, RT_MAXLINE - 1, error_buffer);
	if (count > 0) {
	    error_buffer[count] = '\0';
	    bu_vls_printf(gedp->ged_result_str, "%s", error_buffer);
	}
	bu_vls_free(&header);
	return BRLCAD_ERROR;
    }
    unsigned long long response_id = 0;
    int status = BRLCAD_ERROR;
    size_t result_length = 0;
    if (sscanf(bu_vls_cstr(&header), NIRT_SERVER_PROTOCOL " %llu %d %zu", &response_id,
	    &status, &result_length) != 3 || response_id != request_id) {
	bu_vls_printf(gedp->ged_result_str,
		"Invalid NIRT server response: %s", bu_vls_cstr(&header));
	bu_vls_free(&header);
	return BRLCAD_ERROR;
    }
    bu_vls_free(&header);

    std::string result(result_length, '\0');
    if (!nirt_process_read(session->output, result.data(), result_length))
	return BRLCAD_ERROR;
    size_t carriage_return = 0;
    while ((carriage_return = result.find("\r\n", carriage_return)) !=
	    std::string::npos)
	result.erase(carriage_return, 1);
    if ((DG_QRAY_TEXT(gedp->i->ged_gdp) || status != BRLCAD_OK) &&
	    !result.empty())
	bu_vls_strncat(gedp->ged_result_str, result.data(), result.size());
    return status;
}


static void
nirt_append_output(struct ged *gedp, std::string &pending, const char *data,
	size_t data_len, bool display, bool flush)
{
    if (data_len)
	pending.append(data, data_len);
    size_t line_end = std::string::npos;
    while ((line_end = pending.find('\n')) != std::string::npos) {
	std::string line = pending.substr(0, line_end);
	pending.erase(0, line_end + 1);
	if (display) {
	    struct bu_vls trimmed = BU_VLS_INIT_ZERO;
	    bu_vls_strncpy(&trimmed, line.c_str(), line.size());
	    bu_vls_trimspace(&trimmed);
	    bu_vls_printf(gedp->ged_result_str, "%s\n", bu_vls_cstr(&trimmed));
	    bu_vls_free(&trimmed);
	}
    }

    if (flush && !pending.empty()) {
	if (display) {
	    struct bu_vls trimmed = BU_VLS_INIT_ZERO;
	    bu_vls_strncpy(&trimmed, pending.c_str(), pending.size());
	    bu_vls_trimspace(&trimmed);
	    bu_vls_printf(gedp->ged_result_str, "%s\n", bu_vls_cstr(&trimmed));
	    bu_vls_free(&trimmed);
	}
	pending.clear();
    }
}


static int
nirt_cmd_print(struct ged *gedp, struct nirt_info *np)
{
    if (!gedp || !np || !np->p)
	return BRLCAD_ERROR;

    const int out_fd = bu_process_fileno(np->p, BU_PROCESS_STDOUT);
    const int err_fd = bu_process_fileno(np->p, BU_PROCESS_STDERR);
    bool out_open = (out_fd >= 0);
    bool err_open = (err_fd >= 0);
    bool complete = false;
    std::string out_pending;
    std::string err_pending;
    char buffer[RT_MAXLINE];

    while (!complete || out_open || err_open) {
	bool progressed = false;
	if (out_open && bu_fd_read_ready(out_fd, 0) > 0) {
	    int count = bu_process_read_n(np->p, BU_PROCESS_STDOUT,
		    (int)sizeof(buffer), buffer);
	    if (count > 0)
		nirt_append_output(gedp, out_pending, buffer, (size_t)count,
			DG_QRAY_TEXT(gedp->i->ged_gdp), false);
	    else
		out_open = false;
	    progressed = true;
	}
	if (err_open && bu_fd_read_ready(err_fd, 0) > 0) {
	    int count = bu_process_read_n(np->p, BU_PROCESS_STDERR,
		    (int)sizeof(buffer), buffer);
	    if (count > 0)
		nirt_append_output(gedp, err_pending, buffer, (size_t)count,
			true, false);
	    else
		err_open = false;
	    progressed = true;
	}

	int poll_ret = bu_process_poll(np->p, NULL);
	if (poll_ret < 0)
	    return BRLCAD_ERROR;
	complete = (poll_ret == 1);
	if (complete) {
	    if (out_open && bu_fd_read_ready(out_fd, 0) <= 0)
		out_open = false;
	    if (err_open && bu_fd_read_ready(err_fd, 0) <= 0)
		err_open = false;
	}
	if (!progressed && (!complete || out_open || err_open))
	    (void)bu_snooze(1000);
    }

    nirt_append_output(gedp, out_pending, NULL, 0,
	    DG_QRAY_TEXT(gedp->i->ged_gdp), true);
    nirt_append_output(gedp, err_pending, NULL, 0, true, true);
    return BRLCAD_OK;
}


/**
 * Invoke nirt, optionally using the current view info to drive
 * shot center and direction.
 */
int
ged_nirt_core(struct ged *gedp, int argc, const char *argv[])
{
    // Container holding info common to both setup and printing stages
    struct nirt_info np = {NULL, NULL, NULL, BU_VLS_INIT_ZERO,
	BU_VLS_INIT_ZERO};

    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    /* we know we're the nirt command */
    argc-=(argc>0); argv+=(argc>0);

    /* initialize result */
    bu_vls_trunc(gedp->ged_result_str, 0);

    /* If we don't have the nirt executable, we're out of luck. */
    char nexec_buf[MAXPATHLEN] = {'\0'};
    const char *nexec = bu_dir(nexec_buf, MAXPATHLEN, BU_DIR_BIN, "nirt", BU_DIR_EXT, NULL);
    if (!nexec) {
	bu_vls_printf(gedp->ged_result_str, "ERROR: Unable to find 'nirt' executable.\n");
	return BRLCAD_ERROR;
    }

    /* We will be uniformly freeing all of the main argv contents at the end, so
     * make our own copy of the exec path. */
    char *nirt = bu_strdup(nexec_buf);

    /* Look for options which solely print information to user.  If we have one
     * of those, there's no point in doing the rest of the setup. */
    const char *info_arg = NULL;

    /* To mimic normal option parsing, we want a "last option supplied wins"
     * behavior. */
    for (int i = 0; i < argc; i++) {
	if (BU_STR_EQUAL(argv[i], "-h") ||
		BU_STR_EQUAL(argv[i], "-?") ||
		BU_STR_EQUAL(argv[i], "--help") ||
		BU_STR_EQUAL(argv[i], "-L")) {
	    info_arg = argv[i];
	}
    }

    // If we found something, print and return
    if (info_arg) {
	// load av with request
	const char *av[6] = {NULL};
	av[0] = (const char *)nirt;
	av[1] = info_arg;
	av[2] = "-s";
	av[3] = "-X";
	av[4] = "ged";
	av[5] = NULL;

	bu_process_create(&np.p, (const char **)av, BU_PROCESS_HIDE_WINDOW);
	if (!np.p) {
	    bu_free(nirt, "nirt exec");
	    return BRLCAD_ERROR;
	}

	// open pipes
	np.fp_in = bu_process_file_open(np.p, BU_PROCESS_STDIN);

	/* send quit command to nirt */
	fprintf(np.fp_in, "q\n");
	bu_process_file_close(np.p, BU_PROCESS_STDIN);

	/* Not using the general argv array, so free nirt exec path
	 * individually. */
	bu_free(nirt, "nirt exec");

	nirt_cmd_print(gedp, &np);

	int retcode = bu_process_wait_n(&np.p, 0);
	if (retcode != 0)
	    _ged_wait_status(gedp->ged_result_str, retcode);

	dl_set_wflag(gedp->i->ged_gdp->gd_headDisplay, DOWN);

	return BRLCAD_OK;
    }

    /* Doing work with the database - start setting up */
    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_VIEW(gedp, BRLCAD_ERROR);

    // There are two possible sources of settings - the ones we deduce
    // from view state, and the ones we get from the user.  User supplied
    // always overrides deduced, so we first set up the state-based values
    // to serve as defaults and then process the args to get any user
    // overrides.
    //
    // Execution scripts are an exception to the above - user specified
    // options there are additive to what we use, not instead of.
    struct nirt_cli_opt_vals nv = NIRT_CLI_OPT_INIT;
    np.nv = &nv;

    /* For now, we need to support the deprecated x y z at end of args
     * feature.  Try to be smart about it by skipping this step if all
     * three args at the end aren't valid numbers. */
    int use_input_orig = 0;
    if (argc == 3) {
	int have_xyz = 1;

	// First, see if they are all numbers
	const char *xyz_str[2] = {NULL};
	for (int i = 0; i < 3; i++) {
	    xyz_str[0] = argv[i];
	    if (bu_opt_fastf_t(NULL, 1, (const char **)xyz_str, NULL) != 1) {
		have_xyz = 0;
		break;
	    }
	}

	// If all three are numbers, assume it is an x y z assignment
	if (have_xyz) {
	    bu_log("WARNING: Specifying center with 'x y z' at the end of the nirt command is deprecated - use the --xyz option instead\n");
	    for (int i = 0; i < 3; i++) {
		fastf_t val;
		xyz_str[0] = argv[i];
		bu_opt_fastf_t(NULL, 1, (const char **)xyz_str, &val);
		nv.center_model[i] = val;
	    }

	    // The last three options are now handled
	    use_input_orig = 1;
	    argc -= 3;
	}
    }

    /* Grab settings from ged_drawable */
    unsigned char rgbc[3];

    /* Odd color */
    rgbc[RED] = gedp->i->ged_gdp->gd_qray_odd_color.r;
    rgbc[GRN] = gedp->i->ged_gdp->gd_qray_odd_color.g;
    rgbc[BLU] = gedp->i->ged_gdp->gd_qray_odd_color.b;
    bu_color_from_rgb_chars(&nv.color_odd, rgbc);
    /* Even color */
    rgbc[RED] = gedp->i->ged_gdp->gd_qray_even_color.r;
    rgbc[GRN] = gedp->i->ged_gdp->gd_qray_even_color.g;
    rgbc[BLU] = gedp->i->ged_gdp->gd_qray_even_color.b;
    bu_color_from_rgb_chars(&nv.color_even, rgbc);
    /* Void color */
    rgbc[RED] = gedp->i->ged_gdp->gd_qray_void_color.r;
    rgbc[GRN] = gedp->i->ged_gdp->gd_qray_void_color.g;
    rgbc[BLU] = gedp->i->ged_gdp->gd_qray_void_color.b;
    bu_color_from_rgb_chars(&nv.color_gap, rgbc);
    /* Ovlp color */
    rgbc[RED] = gedp->i->ged_gdp->gd_qray_overlap_color.r;
    rgbc[GRN] = gedp->i->ged_gdp->gd_qray_overlap_color.g;
    rgbc[BLU] = gedp->i->ged_gdp->gd_qray_overlap_color.b;
    bu_color_from_rgb_chars(&nv.color_ovlp, rgbc);

    /* Do a nirt option parse to set nv values based on command line args. */
    if (argc > 0) {
	struct bu_opt_desc *d = nirt_cli_opt_desc(&nv);
	struct bu_vls optparse_msg = BU_VLS_INIT_ZERO;
	int ac = bu_opt_parse(&optparse_msg, argc, (const char **)argv, d);
	if (ac < 0) {
	    bu_free(d, "nirt opt desc");
	    nirt_cli_opt_vals_free(&nv);
	    bu_vls_printf(gedp->ged_result_str, "ERROR: option parsing failed: %s.\n", bu_vls_cstr(&optparse_msg));
	    bu_vls_free(&optparse_msg);
	    return BRLCAD_ERROR;
	} else if (ac > 0) {
	    size_t badopts = 0;
	    for (int i=0; i < ac; i++) {
		if (argv[i][0] == '-') {
		    bu_log("ERROR: unrecognized option %s\n", argv[i]);
		    badopts++;
		}
	    }
	    if (badopts) {
		bu_free(d, "nirt opt desc");
		nirt_cli_opt_vals_free(&nv);
		bu_vls_free(&optparse_msg);
		return BRLCAD_ERROR;
	    }
	}
	argc = ac;
	bu_free(d, "bu_opt_desc");
	bu_vls_free(&optparse_msg);
    }

    int have_user_plotfile = bu_vls_strlen(&nv.plotfile);
    if (!have_user_plotfile) {
	// The user didn't ask us to save the plot file, so we will
	// make a temporary one in the cache and delete it once the
	// run is complete.
	char dir[MAXPATHLEN];
	bu_dir(dir, MAXPATHLEN, BU_DIR_CACHE, NULL);
	if (!bu_file_exists(dir, NULL))
	    bu_mkdir(dir);

	bu_dir(dir, MAXPATHLEN, BU_DIR_CACHE, "nirt", NULL);
	if (!bu_file_exists(dir, NULL))
	    bu_mkdir(dir);

	struct bu_vls ncachefile = BU_VLS_INIT_ZERO;
	bu_vls_sprintf(&ncachefile, "%d_plots.pl", bu_pid());
	bu_dir(dir, MAXPATHLEN, BU_DIR_CACHE, "nirt", bu_vls_cstr(&ncachefile), NULL);
	bu_vls_sprintf(&nv.plotfile, "%s", dir);
    }

    /* Calculate point from xyz point from which to fire the ray, if it was not
     * explicitly supplied by one of the above. */
    if (VNEAR_ZERO(nv.center_model, VUNITIZE_TOL)) {
	struct bview *bv = gedp->ged_gvp;
	VSET(nv.center_model, -bv->gv_center[MDX], -bv->gv_center[MDY], -bv->gv_center[MDZ]);
	/* Because we are preparing an input for the nirt command line, we need
	 * to convert to local units - lower level logic will be expecting
	 * those units and convert back. */
	VSCALE(nv.center_model, nv.center_model, gedp->dbip->dbi_base2local);
    }

    /* Before launching the process, check if user requested objects other than
     * what is drawn and whether those objects are valid */
    int skip_drawn = 0;
    int invalid_obj = 0;
    for (int i = 0; i < argc; i++) {
	if (argv[i][0] == '-') {
	    /* ignore obvious trailing flag */
	    break;
	}
	if (db_lookup(gedp->dbip, argv[i], 0) != RT_DIR_NULL) {
	    skip_drawn = 1;
	    continue;
	}
	/* It might be a path, not just a solid specifier - try that as well */
	struct db_full_path pp;
	db_full_path_init(&pp);
	if (!db_string_to_path(&pp, gedp->dbip, argv[i])) {
	    skip_drawn = 1;
	    db_free_full_path(&pp);
	    continue;
	}
	db_free_full_path(&pp);
	invalid_obj = 1;
    }
    if (invalid_obj) {
	bu_vls_printf(gedp->ged_result_str, "\nUser specified invalid objects.\n");
	return BRLCAD_ERROR;

    }

    struct ged_nirt_process *process = nirt_process_get(gedp, nirt);
    bu_free(nirt, "nirt exec");
    if (!process) {
	bu_vls_printf(gedp->ged_result_str,
		"Unable to launch the persistent NIRT subprocess.\n");
	nirt_cli_opt_vals_free(&nv);
	return BRLCAD_ERROR;
    }

    if (gedp->i->ged_gdp->gd_qray_cmd_echo)
	bu_vls_printf(gedp->ged_result_str, "nirt --ged-server %s\n",
		gedp->dbip->dbi_filename);

    int rgb[3] = {0, 0, 0};
    bu_vls_printf(&np.setup, "plotfile \"%s\"\n",
	    bu_vls_cstr(&nv.plotfile));
    bu_color_to_rgb_ints(&nv.color_odd, &rgb[RED], &rgb[GRN], &rgb[BLU]);
    bu_vls_printf(&np.setup, "color odd %d/%d/%d\n", V3ARGS(rgb));
    bu_color_to_rgb_ints(&nv.color_even, &rgb[RED], &rgb[GRN], &rgb[BLU]);
    bu_vls_printf(&np.setup, "color even %d/%d/%d\n", V3ARGS(rgb));
    bu_color_to_rgb_ints(&nv.color_gap, &rgb[RED], &rgb[GRN], &rgb[BLU]);
    bu_vls_printf(&np.setup, "color gap %d/%d/%d\n", V3ARGS(rgb));
    bu_color_to_rgb_ints(&nv.color_ovlp, &rgb[RED], &rgb[GRN], &rgb[BLU]);
    bu_vls_printf(&np.setup, "color overlap %d/%d/%d\n", V3ARGS(rgb));

    // NOTE: user specified -f, if present, will come later in option
    // processing and override these settings.
    if (DG_QRAY_TEXT(gedp->i->ged_gdp)) {

	if (gedp->i->ged_gdp->gd_qray_fmts) {

	    for (int i = 0; gedp->i->ged_gdp->gd_qray_fmts[i].type != (char)0; ++i) {
		struct ged_qray_fmt *d = &gedp->i->ged_gdp->gd_qray_fmts[i];
		bu_vls_printf(&np.setup, "fmt %c %s\n", d->type,
			bu_vls_cstr(&d->fmt));
	    }

	} else {

	    struct bu_vls ged_fmt_file = BU_VLS_INIT_ZERO;
	    bu_vls_sprintf(&ged_fmt_file, "%s/ged.nrt", bu_dir(NULL, 0, BU_DIR_DATA, "nirt", NULL));
	    std::string s;
	    std::ifstream file;
	    file.open(bu_vls_cstr(&ged_fmt_file));
	    while (std::getline(file, s))
		bu_vls_printf(&np.setup, "%s\n", s.c_str());
	    file.close();
	    bu_vls_free(&ged_fmt_file);
	}

    }


    //**************************************************************************
    // Set up the xyz firing point and ray direction.  These will be consistent
    // for all processing unless overridden by user options, so we only need to
    // set them up once at the beginning.
    //**************************************************************************
    struct bu_vls nirt_cmd = BU_VLS_INIT_ZERO;

    // Base our backout setting on the current_center value
    bu_vls_sprintf(&nirt_cmd, "backout %d", (nv.current_center) ? 0 : 1);
    bu_vls_printf(&np.setup, "%s\n", bu_vls_cstr(&nirt_cmd));

    bu_vls_printf(&np.setup, "useair %d\n", nv.use_air);
    const char *overlap_claims[] = {
	"resolve", "rebuild_fastgen", "rebuild_all", "retain"
    };
    if (nv.overlap_claims >= NIRT_CLI_OVLP_RESOLVE &&
	    nv.overlap_claims <= NIRT_CLI_OVLP_RETAIN)
	bu_vls_printf(&np.setup, "overlap_claims %s\n",
		overlap_claims[nv.overlap_claims]);

    if (BU_PTBL_LEN(&nv.attrs)) {
	bu_vls_printf(&np.setup, "attr");
	for (size_t i = 0; i < BU_PTBL_LEN(&nv.attrs); i++)
	    bu_vls_printf(&np.setup, " %s",
		    (const char *)BU_PTBL_GET(&nv.attrs, i));
	bu_vls_printf(&np.setup, "\n");
    }

    // xyz center - either from the view or by user setting
    bu_vls_sprintf(&nirt_cmd, "xyz %0.17f %0.17f %0.17f", V3ARGS(nv.center_model));
    bu_vls_printf(&np.setup, "%s\n", bu_vls_cstr(&nirt_cmd));

    // calculate the ray direction from the view.
    vect_t dir = VINIT_ZERO;
    VMOVEN(dir, gedp->ged_gvp->gv_rotation + 8, 3);
    VSCALE(dir, dir, -1.0);
    bu_vls_sprintf(&nirt_cmd, "dir %0.17f %0.17f %0.17f", V3ARGS(dir));
    bu_vls_printf(&np.setup, "%s\n", bu_vls_cstr(&nirt_cmd));


    /* If we do have user specified objects, append.  Otherwise, pull from the
     * who list */
    std::vector<std::string> objects;
    if (skip_drawn) {
	for (int i = 0; i < argc; i++)
	    objects.push_back(argv[i]);
    } else {
	size_t drawn_cnt = ged_who_argc(gedp);
	char **who_argv = (char **)bu_calloc(drawn_cnt+1, sizeof(char *), "who_argv");
	/* Note - ged_who_argv sets the last vp to (char *)0 */
	drawn_cnt = ged_who_argv(gedp, who_argv, (const char **)&who_argv[drawn_cnt+1]);
	for (size_t i = 0; i < drawn_cnt; i++)
	    objects.push_back(who_argv[i]);
	bu_free(who_argv, "who_argv");
    }

    // If we have a script stored in the GED structure, start there
    int have_script = 0;
    if (bu_vls_strlen(&gedp->i->ged_gdp->gd_qray_script)) {
	bu_vls_printf(&np.script, "%s\n",
		bu_vls_cstr(&gedp->i->ged_gdp->gd_qray_script));
	have_script = 1;
    }

    /* If the user specified their own scripts, do the work they have asked for.
     * Otherwise, we do a single shot using the view xyz and dir.
     *
     * If we only got -f scripts, those are for formatting setting and we still
     * need to take a shot ourselves.  Otherwise, allow the user scripts full
     * control over what does or doesn't happen shot wise. */
    if (BU_PTBL_LEN(&nv.init_scripts)) {
	for (size_t i = 0; i < BU_PTBL_LEN(&nv.init_scripts); i++) {
	    const char *escript = (const char *)BU_PTBL_GET(&nv.init_scripts, i);
	    bu_vls_printf(&np.script, "%s\n", escript);
	}
    }
    if (!have_script && !nv.script_set) {
	// User output printing shot.
	// printing is formatted with either nirt default or user specified '-f fmt'
	if (use_input_orig) {
	    bu_vls_printf(gedp->ged_result_str, "\nFiring from (%lf, %lf, %lf)...\n",
		    nv.center_model[X], nv.center_model[Y], nv.center_model[Z]);
	} else {
	    bu_vls_printf(gedp->ged_result_str, "\nFiring from view center...\n");
	}
	bu_vls_printf(&np.script, "s\n");
    }

    /* Flush plot output and delimit this request without ending the server. */
    bu_vls_printf(&np.script, "q\n");
    bu_vls_free(&nirt_cmd);

    int retcode = nirt_process_request(gedp, process, objects, &np.setup,
	    &np.script);
    bu_vls_free(&np.setup);
    bu_vls_free(&np.script);
    if (retcode != BRLCAD_OK) {
	if (!bu_vls_strlen(gedp->ged_result_str))
	    bu_vls_printf(gedp->ged_result_str,
		    "NIRT subprocess request failed or was aborted.\n");
	process->invalidated = 1;
	nirt_cli_opt_vals_free(&nv);
	return BRLCAD_ERROR;
    }

    dl_set_wflag(gedp->i->ged_gdp->gd_headDisplay, DOWN);

    /* Whether or not we're doing graphics, if we took a shot we should clear any
     * old objects from prior shots. */
    if (gedp->new_cmd_forms) {
	struct bview *view = gedp->ged_gvp;
	struct bv_scene_obj *nobj = bv_find_obj(view, bu_vls_cstr(&gedp->i->ged_gdp->gd_qray_basename));
	if (nobj)
	    bv_obj_put(nobj);
    } else {
	struct directory **dpv;
	struct bu_vls dp_pattern = BU_VLS_INIT_ZERO;
	bu_vls_sprintf(&dp_pattern, "%s*", bu_vls_cstr(&gedp->i->ged_gdp->gd_qray_basename));
	size_t lscnt = db_ls(gedp->dbip, DB_LS_PHONY, bu_vls_cstr(&dp_pattern), &dpv);
	for (size_t i = 0; i < lscnt; i++)
	    dl_erasePathFromDisplay(gedp, dpv[i]->d_namep, 0);
	bu_vls_free(&dp_pattern);
    }

    /* If we're supposed to do graphics, look for the plot file */
    struct bu_list *vlfree = &rt_vlfree;
    if (DG_QRAY_GRAPHICS(gedp->i->ged_gdp) && bu_vls_strlen(&nv.plotfile)) {
	FILE *fp = fopen(bu_vls_cstr(&nv.plotfile), "rb");
	if (fp) {
	    struct bv_vlblock*vbp = bv_vlblock_init(vlfree, 32);
	    fastf_t csize = gedp->ged_gvp->gv_scale * 0.01;
	    int pret = rt_uplot_to_vlist(vbp, fp, csize, gedp->i->ged_gdp->gd_uplotOutputMode);
	    fclose(fp);
	    if (pret < 0) {
		bu_log("Error loading plot data from %s\n", bu_vls_cstr(&nv.plotfile));
	    } else {
		if (gedp->new_cmd_forms) {
		    struct bview *view = gedp->ged_gvp;
		    struct bv_scene_obj *nobj = bv_vlblock_obj(vbp, view, bu_vls_cstr(&gedp->i->ged_gdp->gd_qray_basename));
		    bu_vls_sprintf(&nobj->s_name, "%s", bu_vls_cstr(&gedp->i->ged_gdp->gd_qray_basename));
		} else {
		    _ged_cvt_vlblock_to_solids(gedp, vbp, bu_vls_cstr(&gedp->i->ged_gdp->gd_qray_basename), 0);
		}

		bv_vlblock_free(vbp);
	    }
	}
	bu_file_delete(bu_vls_cstr(&nv.plotfile));
    }

    /* Delete the plot file, if the user didn't ask for it. */
    if (!have_user_plotfile)
	bu_file_delete(bu_vls_cstr(&nv.plotfile));

    /* Free option memory */
    nirt_cli_opt_vals_free(&nv);

    // Success
    return BRLCAD_OK;
}


int
ged_vnirt_core(struct ged *gedp, int argc, const char *argv[])
{
    int status;
    fastf_t sf = 1.0 * INV_BV;
    vect_t view_ray_orig;
    vect_t center_model;
    double scan[3];
    struct bu_vls x_vls = BU_VLS_INIT_ZERO;
    struct bu_vls y_vls = BU_VLS_INIT_ZERO;
    struct bu_vls z_vls = BU_VLS_INIT_ZERO;
    char **av;
    static const char *usage = "vnirt options vX vY";

    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_DRAWABLE(gedp, BRLCAD_ERROR);
    GED_CHECK_VIEW(gedp, BRLCAD_ERROR);
    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    /* initialize result */
    bu_vls_trunc(gedp->ged_result_str, 0);

    /* must be wanting help */
    if (argc == 1) {
	bu_vls_printf(gedp->ged_result_str, "Usage: %s %s", argv[0], usage);
	return GED_HELP;
    }

    if (argc < 3) {
	bu_vls_printf(gedp->ged_result_str, "Usage: %s %s", argv[0], usage);
	return BRLCAD_ERROR;
    }

    /*
     * The last two arguments are expected to be x, y in view
     * coordinates.  It is also assumed that view z will be the front
     * of the viewing cube.  These coordinates are converted to x, y,
     * z in model coordinates and then converted to local units before
     * being handed to nirt. All other arguments are passed straight
     * through to nirt.
     */
    if (sscanf(argv[argc-2], "%lf", &scan[X]) != 1 ||
	sscanf(argv[argc-1], "%lf", &scan[Y]) != 1) {
	return BRLCAD_ERROR;
    }
    scan[Z] = BV_MAX;
    argc -= 2;

    av = (char **)bu_calloc(1, sizeof(char *) * (argc + 5), "gd_vnirt_cmd: av");

    /* Calculate point from which to fire ray. */
    VSCALE(view_ray_orig, scan, sf);
    MAT4X3PNT(center_model, gedp->ged_gvp->gv_view2model, view_ray_orig);
    /* Initial center_model value will be in base units, and main nirt
     * evaluation path assumes inputs are in local units, so convert. */
    VSCALE(center_model, center_model, gedp->dbip->dbi_base2local);

    bu_vls_printf(&x_vls, "%lf", center_model[X]);
    bu_vls_printf(&y_vls, "%lf", center_model[Y]);
    bu_vls_printf(&z_vls, "%lf", center_model[Z]);

    av[0] = bu_strdup("nirt");

    /* pass modified coordinates to nirt */
    av[1] = bu_strdup("--xyz");
    av[2] = bu_vls_addr(&x_vls);
    av[3] = bu_vls_addr(&y_vls);
    av[4] = bu_vls_addr(&z_vls);

    /* pass remaining arguments to ged nirt command */
    int i = 0;
    for (i = 1; i < argc; ++i)
	av[i+4] = (char *)argv[i];

    av[i] = (char *)NULL;

    status = ged_nirt_core(gedp, argc + 4, (const char **)av);

    bu_free(av[0], "av0");
    bu_free(av[1], "av1");
    bu_vls_free(&x_vls);
    bu_vls_free(&y_vls);
    bu_vls_free(&z_vls);
    bu_free((void *)av, "ged_vnirt_core: av");
    av = NULL;

    return status;
}

#include "../include/plugin.h"

#define GED_NIRT_COMMANDS(X, XID) \
    X(nirt, ged_nirt_core, GED_CMD_DEFAULT) \
    X(query_ray, ged_nirt_core, GED_CMD_DEFAULT) \
    X(vnirt, ged_vnirt_core, GED_CMD_DEFAULT) \
    X(vquery_ray, ged_vnirt_core, GED_CMD_DEFAULT) \

GED_DECLARE_COMMAND_SET(GED_NIRT_COMMANDS)
GED_DECLARE_PLUGIN_MANIFEST("libged_nirt", 1, GED_NIRT_COMMANDS)

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8 cino=N-s
