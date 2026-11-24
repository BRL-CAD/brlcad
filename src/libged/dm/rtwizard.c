/*                         R T W I Z A R D . C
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
/** @file libged/dm/rtwizard.c
 *
 * The rtwizard command.
 *
 */

#include "common.h"

#include <stdlib.h>
#include <string.h>

#ifdef HAVE_SYS_TYPES_H
#  include <sys/types.h>
#endif

#include "bu/app.h"
#include "bu/arg.h"
#include "bu/process.h"
#include "bu/str.h"
#include "dm.h"


#include "../ged_private.h"
#include "fbserv_private.h"

static int
rtwizard_option_matches(const char *arg, char short_name, const char *long_name)
{
    if (arg[0] != '-')
	return 0;
    if (arg[1] != '-')
	return short_name && arg[1] == short_name;
    size_t length = strcspn(arg, "=");
    return strlen(long_name) == length && bu_strncmp(arg, long_name, length) == 0;
}


static int
_ged_run_rtwizard(struct ged *gedp, int cmd_len, const char **gd_rt_cmd,
    const struct bu_process_create_info *create_info)
{
    struct ged_subprocess *run_rtp;
    struct bu_process *p;

    /* rtwizard reports progress on stderr, but merging also prevents an
     * unobserved stdout pipe from filling while the event loop watches it. */
    struct bu_process_create_info process_info = {0};
    if (create_info)
	process_info = *create_info;
    process_info.opts |= BU_PROCESS_OUT_EQ_ERR;
    bu_process_create_ex(&p, (const char **)gd_rt_cmd, &process_info);

    if (!p || bu_process_pid(p) == -1) {
	bu_vls_printf(gedp->ged_result_str, "\nunable to successfully launch subprocess: ");
	for (int i = 0; i < cmd_len; i++) {
	    bu_vls_printf(gedp->ged_result_str, "%s ", gd_rt_cmd[i]);
	}
	bu_vls_printf(gedp->ged_result_str, "\n");
	return BRLCAD_ERROR;
    }

    BU_GET(run_rtp, struct ged_subprocess);
    run_rtp->magic = GED_CMD_MAGIC;
    run_rtp->stdin_active = 0;
    run_rtp->stdout_active = 0;
    run_rtp->stderr_active = 0;
    bu_ptbl_ins(&gedp->ged_subp, (long *)run_rtp);

    run_rtp->p = p;
    run_rtp->aborted = 0;
    run_rtp->gedp = gedp;

    if (gedp->ged_create_io_handler) {
	(*gedp->ged_create_io_handler)(run_rtp, BU_PROCESS_STDERR, _ged_rt_output_handler, (void *)run_rtp);
    }

    return BRLCAD_OK;
}


int
ged_rtwizard_core(struct ged *gedp, int argc, const char *argv[])
{
    char **vp;
    int i;
    int args;
    quat_t quat;
    vect_t eye_model;
    char perspective[32];
    char port[32];
    char width[32];
    char height[32];
    struct bu_vls size_vls = BU_VLS_INIT_ZERO;
    struct bu_vls orient_vls = BU_VLS_INIT_ZERO;
    struct bu_vls eye_vls = BU_VLS_INIT_ZERO;
    char **gd_rt_cmd = NULL;
    int gd_rt_cmd_len = 0;
    int ret = BRLCAD_OK;
    int default_objs = 1;
    int render_spec = 0;
    int use_embedded_fb = 1;
    int size_supplied = 0;
    int using_ipc = 0;
    struct fbserv_obj *fbs;
    struct fb *framebuffer = FB_NULL;
    char rtscript[MAXPATHLEN] = {0};

    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_DRAWABLE(gedp, BRLCAD_ERROR);
    GED_CHECK_VIEW(gedp, BRLCAD_ERROR);
    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    /* initialize result */
    bu_vls_trunc(gedp->ged_result_str, 0);

    /* Unlike the standalone application, a libged invocation has a natural
     * object default: the geometry in the active view.  Explicit role lists
     * continue to take precedence. */
    for (i = 1; i < argc; i++) {
	if (BU_STR_EQUAL(argv[i], "--"))
	    break;
	if (rtwizard_option_matches(argv[i], 'o', "--output-file") ||
	    rtwizard_option_matches(argv[i], 'd', "--fbserv-device") ||
	    rtwizard_option_matches(argv[i], 'p', "--fbserv-port") ||
	    rtwizard_option_matches(argv[i], 0, "--frame-dir") ||
	    rtwizard_option_matches(argv[i], 0, "--save-view-keyframe"))
	    use_embedded_fb = 0;
	if (rtwizard_option_matches(argv[i], 0, "--render-spec"))
	    render_spec = 1;
	if (rtwizard_option_matches(argv[i], 'c', "--color-objects") ||
	    rtwizard_option_matches(argv[i], 'l', "--line-objects") ||
	    rtwizard_option_matches(argv[i], 'g', "--ghost-objects"))
	    default_objs = 0;
	if (rtwizard_option_matches(argv[i], 's', "--size"))
	    size_supplied = 1;
    }
    if (render_spec) {
	/* A full specification supplies the scene and output.  The partial
	 * animation overlay still uses the active view and drawn objects. */
	default_objs = 0;
	use_embedded_fb = 0;
    }

    if (default_objs && !ged_who_argc(gedp)) {
	bu_vls_printf(gedp->ged_result_str, "no objects displayed\n");
	return BRLCAD_ERROR;
    }

    fbs = gedp->ged_fbs;
    if (use_embedded_fb && fbs && (fbs->fbs_open_ipc_client_handler ||
	    (fbs->fbs_is_listening && fbs->fbs_listen_on_port && fbs->fbs_open_server_handler)))
	framebuffer = dm_get_fb((struct dm *)gedp->ged_gvp->dmp);
    use_embedded_fb = framebuffer != FB_NULL;
    int use_fb_dimensions = use_embedded_fb && !size_supplied;

    struct bu_process_create_info create_info = {0};
    const char *env_overrides[5] = {NULL, NULL, NULL, NULL, NULL};
    int inherit_fds[2] = {-1, -1};
    char auth_env[sizeof("FBSERV_TOKEN=") + sizeof(fbs->fbs_auth_token)] = {0};
    char pin_env[sizeof("FBSERV_TLS_PIN=") + PKG_TLS_FINGERPRINT_HEX_LEN + 1] = {0};
    if (use_embedded_fb) {
	fbs->fbs_fbp = framebuffer;
	if (fbs->fbs_open_ipc_client_handler &&
	    _ged_open_fbs_ipc(gedp, &create_info, env_overrides, inherit_fds) == BRLCAD_OK) {
	    using_ipc = 1;
	    bu_strlcpy(port, "0", sizeof(port));
	} else {
	    if (!fbs->fbs_is_listening || !fbs->fbs_listen_on_port ||
		!fbs->fbs_open_server_handler || fbs_open(fbs, 0) != BRLCAD_OK) {
		bu_vls_printf(gedp->ged_result_str, "could not open embedded framebuffer server\n");
		return BRLCAD_ERROR;
	    }
	    snprintf(port, sizeof(port), "%d", fbs->fbs_listener.fbsl_port);
	    if (_ged_configure_fbs_transport(gedp, &create_info, env_overrides,
		auth_env, sizeof(auth_env), pin_env, sizeof(pin_env)) != BRLCAD_OK) {
		bu_vls_printf(gedp->ged_result_str, "could not configure embedded framebuffer authentication\n");
		return BRLCAD_ERROR;
	    }
	}
    }

    /* The executable replaces argv[0]. Reserve space for injected options
     * and one terminating NULL. */
    args = argc + 1 + 2 + 2 + 2 + 2 + 1;
    if (gedp->ged_gvp->gv_perspective > 0)
	args += 2;
    if (use_embedded_fb)
	args += 2;
    if (use_fb_dimensions)
	args += 4;
    if (default_objs)
	args += (int)ged_who_argc(gedp);
    gd_rt_cmd = (char **)bu_calloc(args, sizeof(char *), "alloc gd_rt_cmd");
    bu_dir(rtscript, sizeof(rtscript), BU_DIR_BIN, "rtwizard", BU_DIR_EXT, NULL);

    _ged_rt_set_eye_model(gedp, eye_model);
    quat_mat2quat(quat, gedp->ged_gvp->gv_rotation);

    bu_vls_printf(&size_vls, "%.15e", gedp->ged_gvp->gv_size);
    bu_vls_printf(&orient_vls, "%.15e %.15e %.15e %.15e", V4ARGS(quat));
    bu_vls_printf(&eye_vls, "%.15e %.15e %.15e", V3ARGS(eye_model));

    vp = &gd_rt_cmd[0];
    *vp++ = rtscript;
    *vp++ = "--no-gui";
    if (!render_spec) {
	*vp++ = "--viewsize";
	*vp++ = bu_vls_addr(&size_vls);
	*vp++ = "--orientation";
	*vp++ = bu_vls_addr(&orient_vls);
	*vp++ = "--eye_pt";
	*vp++ = bu_vls_addr(&eye_vls);

	if (gedp->ged_gvp->gv_perspective > 0) {
	    *vp++ = "--perspective";
	    snprintf(perspective, sizeof(perspective), "%g", gedp->ged_gvp->gv_perspective);
	    *vp++ = perspective;
	}
	*vp++ = "-i";
	*vp++ = gedp->dbip->dbi_filename;
    }

    if (use_embedded_fb) {
	*vp++ = "-p";
	*vp++ = port;
    }
    if (use_fb_dimensions) {
	snprintf(width, sizeof(width), "%d", fb_getwidth(framebuffer));
	snprintf(height, sizeof(height), "%d", fb_getheight(framebuffer));
	*vp++ = "-w";
	*vp++ = width;
	*vp++ = "-n";
	*vp++ = height;
    }

    /* Append all args */
    for (i = 1; i < argc; i++)
	*vp++ = (char *)argv[i];

    if (default_objs) {
	int objcnt = ged_who_argv(gedp, vp, (const char **)&gd_rt_cmd[args]);
	vp += objcnt;
    }
    *vp = 0;

    /*
     * Accumulate the command string.
     */
    vp = &gd_rt_cmd[0];
    while (*vp)
	bu_vls_printf(gedp->ged_result_str, "%s ", *vp++);
    bu_vls_printf(gedp->ged_result_str, "\n");

    gd_rt_cmd_len = vp - gd_rt_cmd;

    ret = _ged_run_rtwizard(gedp, gd_rt_cmd_len, (const char **)gd_rt_cmd,
	use_embedded_fb ? &create_info : NULL);

    if (using_ipc)
	fbs_close_ipc_child(fbs);
    if (ret == BRLCAD_OK && use_embedded_fb && !gedp->ged_gvp->gv_s->gv_fb_mode)
	gedp->ged_gvp->gv_s->gv_fb_mode = 2;

    bu_free(gd_rt_cmd, "free gd_rt_cmd");

    bu_vls_free(&size_vls);
    bu_vls_free(&orient_vls);
    bu_vls_free(&eye_vls);

    return ret;
}


static const struct bu_arg_operand rtwizard_schema_operands[] = {
    BU_ARG_OPERAND("arguments", BU_ARG_VALUE_RAW, 0, BU_ARG_COUNT_UNLIMITED,
	"Arguments passed to rtwizard", NULL),
    BU_ARG_OPERAND_NULL
};
const struct bu_arg_schema rtwizard_cmd_schema = {
    "rtwizard", "Launch rtwizard for the current view", NULL,
    rtwizard_schema_operands, BU_ARG_PARSE_STOP_AT_FIRST_OPERAND,
    BU_ARG_SCHEMA_CONSTRAINTS(NULL, NULL)
};
/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
