/*              B O T _ F L O O D _ O C C U P A N C Y . H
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
/** @file libged/bot/bot_flood_occupancy.h
 *
 * Private occupancy-grid support for the BoT flood classifier.
 */

#ifndef LIBGED_BOT_FLOOD_OCCUPANCY_H
#define LIBGED_BOT_FLOOD_OCCUPANCY_H

#include "common.h"

/* Suppress warnings from OpenVDB and its transitive headers. */
#if defined(__GNUC__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wunused-parameter"
#  pragma GCC diagnostic ignored "-Wshadow"
#  pragma GCC diagnostic ignored "-Wpedantic"
#  pragma GCC diagnostic ignored "-Wignored-attributes"
#endif

#include <openvdb/openvdb.h>

#if defined(__GNUC__)
#  pragma GCC diagnostic pop
#endif

struct rt_i;

/**
 * Voxelize a prepped raytrace instance into a solid-occupancy grid.
 *
 * Rays are shot in +X, +Y, and +Z.  Active voxels have centers inside
 * the solid geometry.  The grid has a one-cell exterior padding layer.
 */
openvdb::BoolGrid::Ptr bot_flood_occupancy_grid(struct rt_i *rtip,
					       double voxel_size,
					       int *nx, int *ny, int *nz);

#endif /* LIBGED_BOT_FLOOD_OCCUPANCY_H */

/*
 * Local Variables:
 * mode: C++
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
