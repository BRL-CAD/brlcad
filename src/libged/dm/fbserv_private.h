/*                 F B S E R V _ P R I V A T E . H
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
/** @file libged/dm/fbserv_private.h
 *
 * Framebuffer subprocess setup shared by ert and rtwizard.
 */

#include "common.h"

#ifndef GED_DM_FBSERV_PRIVATE_H
#define GED_DM_FBSERV_PRIVATE_H

#include "bu/process.h"

struct ged;

__BEGIN_DECLS

extern int _ged_open_fbs_ipc(
	struct ged *gedp,
	struct bu_process_create_info *create_info,
	const char *env_overrides[2],
	int inherit_fds[2]);
extern int _ged_configure_fbs_transport(
	struct ged *gedp,
	struct bu_process_create_info *create_info,
	const char *env_overrides[5],
	char *auth_env,
	size_t auth_env_size,
	char *pin_env,
	size_t pin_env_size);

__END_DECLS

#endif /* GED_DM_FBSERV_PRIVATE_H */

/*
 * Local Variables:
 * mode: C++
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
