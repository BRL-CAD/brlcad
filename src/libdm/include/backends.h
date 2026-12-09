/*                    B A C K E N D S . H
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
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
/** @file backends.h
 *
 * Internal C++ access to the lazily discovered backend registries.
 */

#include "common.h"

#ifndef DM_BACKENDS_H
#define DM_BACKENDS_H

#include <map>
#include <string>

#include "dm/defines.h"

/* The discovery policy is shared by rendering and standalone UI providers. */
bool dm_plugin_scan_allowed();

/* Access initializes backend discovery on first use. */
const std::map<std::string, const struct dm *> &dm_backend_map();
const std::map<std::string, const struct fb *> &fb_backend_map();

#endif /* DM_BACKENDS_H */

/*
 * Local Variables:
 * mode: C++
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
