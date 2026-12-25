/*                    B O T _ O P E N V D B . H
 * BRL-CAD
 *
 * Copyright (c) 2024-2026 United States Government as represented by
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
/** @file librt/primitives/bot/bot_openvdb.h
 *
 * Private OpenVDB BoT repair declaration.
 */

#ifndef LIBRT_BOT_OPENVDB_H
#define LIBRT_BOT_OPENVDB_H

#include "common.h"

#include "rt/geom.h"

struct rt_bot_internal *rt_bot_openvdb_repair(struct rt_bot_internal *bot, double voxel_size);
struct rt_bot_internal *rt_bot_openvdb_plate_to_vol(struct rt_bot_internal *bot, double voxel_size);

#endif /* LIBRT_BOT_OPENVDB_H */

/*
 * Local Variables:
 * mode: C++
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
