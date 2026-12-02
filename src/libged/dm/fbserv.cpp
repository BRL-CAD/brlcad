/*                         F B S E R V . C P P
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
/** @file libged/dm/fbserv.cpp
 *
 * Framebuffer subprocess setup shared by ert and rtwizard.
 */

#include "common.h"

#include <cstdio>

#include "ged.h"
#include "pkg.h"
#include "fbserv_private.h"


int
_ged_open_fbs_ipc(struct ged *gedp, struct bu_process_create_info *create_info,
    const char *env_overrides[2], int inherit_fds[2])
{
    if (!gedp || !gedp->ged_fbs || !create_info || !env_overrides ||
	!inherit_fds)
	return BRLCAD_ERROR;

    *create_info = {};
    env_overrides[0] = NULL;
    env_overrides[1] = NULL;
    inherit_fds[0] = -1;
    inherit_fds[1] = -1;

    if (fbs_open_ipc(gedp->ged_fbs) != BRLCAD_OK) {
	return BRLCAD_ERROR;
    }

    env_overrides[0] = fbs_ipc_child_addr_env(gedp->ged_fbs);
    env_overrides[1] = NULL;
    create_info->env_overrides = env_overrides;
    create_info->inherit_fd_count = fbs_ipc_child_fds(gedp->ged_fbs,
	inherit_fds);
    create_info->inherit_fds = inherit_fds;
    if (env_overrides[0] && create_info->inherit_fd_count)
	return BRLCAD_OK;

    fbs_close(gedp->ged_fbs);
    *create_info = {};
    env_overrides[0] = NULL;
    inherit_fds[0] = -1;
    inherit_fds[1] = -1;
    return BRLCAD_ERROR;
}


int
_ged_configure_fbs_transport(struct ged *gedp,
    struct bu_process_create_info *create_info,
    const char *env_overrides[5], char *auth_env, size_t auth_env_size,
    char *pin_env, size_t pin_env_size)
{
    size_t env_index;
    const char *fingerprint;
    const char *token;
    int written;

    if (!gedp || !gedp->ged_fbs || !create_info || !env_overrides ||
	!auth_env || !auth_env_size || !pin_env || !pin_env_size)
	return BRLCAD_ERROR;

    token = fbs_generate_token(gedp->ged_fbs);
    if (!token)
	return BRLCAD_ERROR;
    written = snprintf(auth_env, auth_env_size, "FBSERV_TOKEN=%s", token);
    if (written < 0 || (size_t)written >= auth_env_size)
	return BRLCAD_ERROR;

    gedp->ged_fbs->fbs_require_auth = 1;
    env_index = env_overrides[0] ? 1 : 0;
    env_overrides[env_index] = auth_env;
    env_index++;

    if (pkg_tls_available()) {
	if (!gedp->ged_fbs->fbs_tls_ctx &&
	    fbs_tls_enable(gedp->ged_fbs, NULL, NULL) != BRLCAD_OK)
	    return BRLCAD_ERROR;
	fingerprint = fbs_tls_fingerprint(gedp->ged_fbs);
	if (!fingerprint)
	    return BRLCAD_ERROR;
	written = snprintf(pin_env, pin_env_size, "FBSERV_TLS_PIN=%s",
	    fingerprint);
	if (written < 0 || (size_t)written >= pin_env_size)
	    return BRLCAD_ERROR;
	env_overrides[env_index++] = "FBSERV_TLS=1";
	env_overrides[env_index++] = pin_env;
    }
    env_overrides[env_index] = NULL;
    create_info->env_overrides = env_overrides;
    return BRLCAD_OK;
}


/*
 * Local Variables:
 * mode: C++
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
