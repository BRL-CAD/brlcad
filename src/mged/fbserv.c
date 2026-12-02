/*                        F B S E R V . C
 * BRL-CAD
 *
 * Copyright (c) 1995-2026 United States Government as represented by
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
/** @file mged/fbserv.c
 *
 * MGED-specific listener policy for the shared embedded framebuffer server.
 */

#include "common.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "bu/env.h"
#include "bu/log.h"
#include "dm/fbserv.h"
#include "tclcad/setup.h"

#include "./mged.h"
#include "./mged_dm.h"

#include "../fbserv/auth.h"


static void
mged_fbserv_error(const char *message)
{
    bu_log("%s", message);
}


static int
mged_fbserv_has_ipv4_listener(Tcl_Channel channel)
{
    Tcl_DString socket_names;
    const char **values = NULL;
    int value_count = 0;
    int have_ipv4 = 0;
    enum { SOCKET_NAME_FIELD_COUNT = 3 };

    Tcl_DStringInit(&socket_names);
    if (Tcl_GetChannelOption(NULL, channel, "-sockname", &socket_names) != TCL_OK)
	goto done;
    if (Tcl_SplitList(NULL, Tcl_DStringValue(&socket_names), &value_count,
	    &values) != TCL_OK)
	goto done;

    for (int i = 0; i + SOCKET_NAME_FIELD_COUNT <= value_count;
	 i += SOCKET_NAME_FIELD_COUNT) {
	if (!strchr(values[i], ':')) {
	    have_ipv4 = 1;
	    break;
	}
    }

done:
    if (values)
	Tcl_Free((char *)values);
    Tcl_DStringFree(&socket_names);
    return have_ipv4;
}


static void
mged_fbserv_new_client(ClientData client_data, Tcl_Channel channel,
	char *UNUSED(host), int UNUSED(port))
{
    struct fbserv_listener *listener = (struct fbserv_listener *)client_data;
    struct fbserv_obj *fbsp = listener ? listener->fbsl_fbsp : NULL;
    struct pkg_conn *connection;
    ClientData handle;

    if (!fbsp || Tcl_GetChannelHandle(channel, TCL_READABLE, &handle) != TCL_OK ||
	(uintptr_t)handle > INT_MAX) {
	if (fbsp)
	    Tcl_Close((Tcl_Interp *)fbsp->fbs_interp, channel);
	return;
    }

    connection = pkg_borrow_socket((int)(uintptr_t)handle, fbs_pkg_switch(),
	mged_fbserv_error);
    if (connection == PKC_ERROR) {
	Tcl_Close((Tcl_Interp *)fbsp->fbs_interp, channel);
	return;
    }
    (void)fbs_new_client(fbsp, connection, (void *)channel);
}


static int
mged_fbserv_listen_on_port(struct fbserv_obj *fbsp, int port)
{
    Tcl_Channel channel = Tcl_OpenTcpServer((Tcl_Interp *)fbsp->fbs_interp,
	port, NULL, mged_fbserv_new_client,
	(ClientData)&fbsp->fbs_listener);

    if (!channel)
	return 0;
    if (!mged_fbserv_has_ipv4_listener(channel)) {
	Tcl_Close((Tcl_Interp *)fbsp->fbs_interp, channel);
	return 0;
    }
    fbsp->fbs_listener.fbsl_chan = (void *)channel;
    return 1;
}


static void
mged_fbserv_updated(void *client_data)
{
    struct mged_dm *display_manager = (struct mged_dm *)client_data;

    if (!display_manager)
	return;
    display_manager->dm_dirty = 1;
    if (display_manager->dm_dmp)
	dm_set_dirty(display_manager->dm_dmp, 1);
}


static void
mged_fbserv_configure(struct mged_state *state,
	struct mged_dm *display_manager)
{
    struct fbserv_obj *fbsp = &display_manager->dm_fbs;

    fbsp->fbs_fbp = display_manager->dm_fbp;
    fbsp->fbs_interp = state->interp;
    fbsp->fbs_listener.fbsl_fbsp = fbsp;
    fbsp->fbs_listener.fbsl_fd = -1;
    fbsp->fbs_callback = mged_fbserv_updated;
    fbsp->fbs_clientData = display_manager;
    tclcad_configure_fbserv_handlers(fbsp);
    fbsp->fbs_listen_on_port = mged_fbserv_listen_on_port;
}


void
mged_fbserv_set_active_session(struct mged_dm *display_manager)
{
    const char *token = "";
    const char *fingerprint = "";

    if (display_manager && display_manager->dm_fbs.fbs_listener.fbsl_chan) {
	if (display_manager->dm_fbs.fbs_auth_token[0])
	    token = display_manager->dm_fbs.fbs_auth_token;
	if (fbs_tls_fingerprint(&display_manager->dm_fbs))
	    fingerprint = fbs_tls_fingerprint(&display_manager->dm_fbs);
    }

    if (bu_setenv(FBSERV_AUTH_TOKEN_ENVVAR, token, 1) != 0)
	bu_log("MGED: unable to update the framebuffer session token\n");
    if (bu_setenv("FBSERV_TLS_PIN", fingerprint, 1) != 0)
	bu_log("MGED: unable to update the framebuffer TLS pin\n");
}


static void
mged_fbserv_clear_session(struct mged_dm *display_manager)
{
    display_manager->dm_fbs.fbs_auth_token[0] = '\0';
    display_manager->dm_fbs.fbs_require_auth = 0;
    mged_fbserv_set_active_session(display_manager);
}


void
fbserv_set_port(const struct bu_structparse *UNUSED(sp),
	const char *UNUSED(c1), void *UNUSED(v1), const char *UNUSED(c2),
	void *UNUSED(v2))
{
    struct mged_state *s = MGED_STATE;
    struct mged_dm *display_manager = s->mged_curr_dm;
    struct fbserv_obj *fbsp = &display_manager->dm_fbs;
    const char *tls_requested;
    int requested_port = mged_variables->mv_port;

    if (fbsp->fbs_listener.fbsl_chan) {
	(void)fbs_close(fbsp);
	mged_fbserv_clear_session(display_manager);
    }

    if (!mged_variables->mv_listen)
	return;
    if (!mged_variables->mv_fb) {
	mged_variables->mv_listen = 0;
	return;
    }

    mged_fbserv_configure(s, display_manager);
    if (fbs_create_token(fbsp->fbs_auth_token,
	    sizeof(fbsp->fbs_auth_token)) != BRLCAD_OK) {
	bu_log("Unable to generate a secure framebuffer session token\n");
	mged_variables->mv_listen = 0;
	return;
    }
    fbsp->fbs_require_auth = 0;

    tls_requested = getenv("FBSERV_TLS");
    if (tls_requested && tls_requested[0] &&
	fbs_tls_enable(fbsp, NULL, NULL) != BRLCAD_OK) {
	bu_log("Unable to enable TLS for the MGED framebuffer server\n");
	mged_variables->mv_listen = 0;
	mged_fbserv_clear_session(display_manager);
	return;
    }

    if (fbs_open(fbsp, requested_port) != BRLCAD_OK) {
	bu_log("fbserv_set_port: failed to open a framebuffer listener\n");
	mged_variables->mv_port = requested_port;
	mged_variables->mv_listen = 0;
	mged_fbserv_clear_session(display_manager);
	return;
    }

    mged_variables->mv_port = fbsp->fbs_listener.fbsl_port;
    mged_fbserv_set_active_session(display_manager);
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
