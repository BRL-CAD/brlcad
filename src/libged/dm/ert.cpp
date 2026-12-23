/*                         E R T . C P P
 * BRL-CAD
 *
 * Copyright (c) 2008-2026 United States Government as represented by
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
/** @file libged/dm/ert.c
 *
 * Raytrace the current view and display the results in the current
 * embedded fb.
 *
 */

#include "common.h"

#include <algorithm>
#include <vector>
#include <string>

#include <stdlib.h>
#include <string.h>

#ifdef HAVE_SYS_TYPES_H
#  include <sys/types.h>
#endif
#include "bresource.h"

#include "bu/app.h"
#include "bu/process.h"
#include "raytrace.h"
#include "dm.h"

#include "../ged_private.h"
#include "fbserv_private.h"

extern "C" int
ged_ert_core(struct ged *gedp, int argc, const char *argv[])
{
    static const char *usage =
	"Usage: ert [-h] [--rect] [rt-options] [-- object ...]\n"
	"Raytrace the current view into its embedded framebuffer.  Standard rt\n"
	"options are forwarded; use --rect to limit rendering to the active view\n"
	"rectangle and -o file.pix to also save the rendered image.\n";

    int ret = BRLCAD_OK;

    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_DRAWABLE(gedp, BRLCAD_ERROR);
    GED_CHECK_VIEW(gedp, BRLCAD_ERROR);
    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    /* initialize result */
    bu_vls_trunc(gedp->ged_result_str, 0);

    if (argc == 2 && (BU_STR_EQUAL(argv[1], "-h") ||
	BU_STR_EQUAL(argv[1], "--help"))) {
	bu_vls_printf(gedp->ged_result_str, "%s", usage);
	return GED_HELP;
    }

    if (!gedp->ged_gvp) {
	bu_vls_printf(gedp->ged_result_str, "no current view set\n");
	return BRLCAD_ERROR;
    }

    bool use_rect = false;
    for (int i = 1; i < argc && !BU_STR_EQUAL(argv[i], "--"); i++) {
	if (BU_STR_EQUAL(argv[i], "--rect"))
	    use_rect = true;
    }

    int rect_min_x = 0;
    int rect_min_y = 0;
    int rect_max_x = 0;
    int rect_max_y = 0;
    if (use_rect) {
	const struct bv_interactive_rect_state *rect = &gedp->ged_gvp->gv_s->gv_rect;
	if (!rect->dim[X] || !rect->dim[Y]) {
	    bu_vls_printf(gedp->ged_result_str, "view rectangle is empty\n");
	    return BRLCAD_ERROR;
	}
	rect_min_x = rect->pos[X];
	rect_min_y = rect->pos[Y];
	rect_max_x = rect->pos[X] + rect->dim[X];
	rect_max_y = rect->pos[Y] + rect->dim[Y];
	if (rect_min_x > rect_max_x)
	    std::swap(rect_min_x, rect_max_x);
	if (rect_min_y > rect_max_y)
	    std::swap(rect_min_y, rect_max_y);
	dm_set_fb_refresh_rect((struct dm *)gedp->ged_gvp->dmp, 1);
    }

    struct dm *dmp = (struct dm *)gedp->ged_gvp->dmp;
    if (!dmp) {
	bu_vls_printf(gedp->ged_result_str, "no current display manager set\n");
	return BRLCAD_ERROR;
    }

    struct fb *fbp = dm_get_fb(dmp);
    if (!fbp) {
	bu_vls_printf(gedp->ged_result_str, "attached display manager has no embedded framebuffer\n");
	return BRLCAD_ERROR;
    }

    if (!ged_who_argc(gedp)) {
	bu_vls_printf(gedp->ged_result_str, "no objects displayed\n");
	return BRLCAD_ERROR;
    }

    // If the framebuffer is not displayed, enable it in underlay mode so the
    // output is visible.  TODO - we can support a -Q option or some such to
    // suppress this behavior, but since the fb isn't up in default usage the
    // behavior of ert is a bit too cryptic without doing this...
    if (!gedp->ged_gvp->gv_s->gv_fb_mode)
	gedp->ged_gvp->gv_s->gv_fb_mode = 2;

    // Have a framebuffer to target and objects to raytrace.  Next we need a
    // framebuffer server.
    struct fbserv_obj *fbs = gedp->ged_fbs;
    fbs->fbs_fbp = fbp;
    struct bu_process_create_info create_info = {};
    const char *env_overrides[5] = {NULL, NULL, NULL, NULL, NULL};
    int inherit_fds[2] = {-1, -1};
    char auth_env[sizeof("FBSERV_TOKEN=") + sizeof(fbs->fbs_auth_token)] = {0};
    char pin_env[sizeof("FBSERV_TLS_PIN=") + PKG_TLS_FINGERPRINT_HEX_LEN + 1] = {0};

    /* Prefer local IPC to avoid TCP port binding, firewall traversal, and
     * port collisions.  Fall back to the traditional TCP listen path when
     * IPC is unavailable. */
    bool using_ipc = false;
    if (fbs->fbs_open_ipc_client_handler &&
	_ged_open_fbs_ipc(gedp, &create_info, env_overrides,
	    inherit_fds) == BRLCAD_OK) {
	using_ipc = true;
    } else {
	if (!fbs->fbs_is_listening || fbs_open(fbs, 0) != BRLCAD_OK) {
	    bu_vls_printf(gedp->ged_result_str, "could not open fb server\n");
	    return BRLCAD_ERROR;
	}
    }
    if (!using_ipc) {
	create_info = {};
	if (_ged_configure_fbs_transport(gedp, &create_info, env_overrides,
		auth_env, sizeof(auth_env), pin_env, sizeof(pin_env)) != BRLCAD_OK) {
	    bu_vls_printf(gedp->ged_result_str,
		"could not configure framebuffer authentication\n");
	    return BRLCAD_ERROR;
	}
    }

    // Assemble the arguments
    struct bu_vls wstr = BU_VLS_INIT_ZERO;
    std::vector<std::string> args;

    char rt[MAXPATHLEN] = {0};
    bu_dir(rt, MAXPATHLEN, BU_DIR_BIN, "rt", BU_DIR_EXT, NULL);
    args.push_back(std::string(rt));
    args.push_back(std::string("-F"));
    if (using_ipc) {
	/* Any numeric framebuffer spec routes through if_remote.c, which will
	 * detect PKG_ADDR and use the IPC channel instead of TCP.         */
	args.push_back(std::string("0"));
    } else {
	args.push_back(std::to_string(fbs->fbs_listener.fbsl_port));
    }
    args.push_back(std::string("-M"));

    /* Render at the drawable's resolution; the view rectangle is in window
     * units, which differ from pixels on high-DPI displays. */
    int width = dm_get_pixel_width(dmp);
    int height = dm_get_pixel_height(dmp);
    if (use_rect && dm_get_width(dmp) > 0 && dm_get_height(dmp) > 0) {
	const double xscale = (double)width / dm_get_width(dmp);
	const double yscale = (double)height / dm_get_height(dmp);
	rect_min_x = (int)(rect_min_x * xscale);
	rect_max_x = (int)(rect_max_x * xscale);
	rect_min_y = (int)(rect_min_y * yscale);
	rect_max_y = (int)(rect_max_y * yscale);
    }

    args.push_back(std::string("-w"));
    args.push_back(std::to_string(width));
    args.push_back(std::string("-n"));
    args.push_back(std::to_string(height));
    args.push_back(std::string("-V"));
    double aspect = (double)width/(double)height;
    bu_vls_sprintf(&wstr, "%.14e", aspect);
    args.push_back(std::string(bu_vls_cstr(&wstr)));
    if (gedp->ged_gvp->gv_perspective > 0) {
	args.push_back(std::string("-p"));
	bu_vls_sprintf(&wstr, "%.14e", gedp->ged_gvp->gv_perspective);
	args.push_back(std::string(bu_vls_cstr(&wstr)));
    }

    if (use_rect) {
	args.push_back(std::string("-j"));
	args.push_back(std::to_string(rect_min_x) + "," +
	    std::to_string(rect_min_y) + "," +
	    std::to_string(rect_max_x) + "," +
	    std::to_string(rect_max_y));
	const int *background = gedp->ged_gvp->gv_s->gv_rect.bg;
	args.push_back(std::string("-C"));
	args.push_back(std::to_string(background[0]) + "/" +
	    std::to_string(background[1]) + "/" +
	    std::to_string(background[2]));
    }

    // Everything before the "--" argument is incorporated into the
    // initial command args
    int units_supplied = 0;
    int i = 0;
    for (i = 1; i < argc; i++) {
	if (BU_STR_EQUAL(argv[i], "--rect")) {
	    continue;
	} else if (argv[i][0] == '-' && argv[i][1] == '-' && argv[i][2] == '\0') {
	    ++i;
	    break;
	}
	if (BU_STR_EQUAL(argv[i], "-u") ||
	    BU_STR_EQUAL(argv[i], "--units") ||
	    (argv[i][0] == '-' && argv[i][1] == 'u' && strlen(argv[i]) > 2) ||
	    bu_strncmp(argv[i], "--units=", 8) == 0) {
	    units_supplied = 1;
	}
	args.push_back(std::string(argv[i]));
    }

    /* default to local units when not specified on command line */
    if (!units_supplied) {
	args.push_back(std::string("-u"));
	args.push_back(std::string("model"));
    }

    args.push_back(std::string(gedp->dbip->dbi_filename));

    int gd_rt_cmd_len = (int)args.size();
    char **gd_rt_cmd = (char **)bu_calloc(gd_rt_cmd_len + ged_who_argc(gedp), sizeof(char *), "alloc gd_rt_cmd");
    for (size_t j = 0; j < args.size(); j++) {
	gd_rt_cmd[j] = bu_strdup(args[j].c_str());
    }

    // If we need to do something at the end of the ert cmd, find out - we'll have to pass that on to the rt
    // subprocess control.
    bu_clbk_t clbk = NULL;
    void *u1 = NULL;
    void *u2 = NULL;
    ged_clbk_get(&clbk, &u2, gedp, "ert", BU_CLBK_LINGER);

    // We need to know the pid of the rt command that has been launched
    int rt_pid = -1;

    ret = _ged_run_rt(gedp, gd_rt_cmd_len, (const char **)gd_rt_cmd,
	(argc - i), &(argv[i]), 0, &rt_pid, clbk, u2,
	&create_info);

    if (using_ipc)
	fbs_close_ipc_child(fbs);

    clbk = NULL;
    u1 = (void *)&rt_pid;
    u2 = NULL;
    ged_clbk_get(&clbk, &u2, gedp, "ert", BU_CLBK_DURING);

    if (clbk)
	(*clbk)(argc, argv, u1, u2);

    bu_vls_free(&wstr);
    for (size_t j = 0; j < args.size(); j++) {
	bu_free(gd_rt_cmd[j], "free gd_rt_cmd arg");
    }
    bu_free(gd_rt_cmd, "free gd_rt_cmd");

    return ret;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8

