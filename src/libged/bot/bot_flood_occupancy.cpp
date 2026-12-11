/*          B O T _ F L O O D _ O C C U P A N C Y . C P P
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
/** @file libged/bot/bot_flood_occupancy.cpp
 *
 * Private occupancy-grid support for the BoT flood classifier.
 */

#include "common.h"

#include <algorithm>
#include <cmath>

#include "bot_flood_occupancy.h"

#include "vmath.h"
#include "rt/application.h"
#include "rt/ray_partition.h"
#include "rt/seg.h"
#include "raytrace.h"


static constexpr int GRID_PADDING = 1;
static constexpr int GRID_PADDING_TOTAL = 2 * GRID_PADDING;
static constexpr double VOXEL_CENTER_OFFSET = 0.5;


enum occupancy_axis {
    OCCUPANCY_AXIS_X = X,
    OCCUPANCY_AXIS_Y = Y,
    OCCUPANCY_AXIS_Z = Z
};


struct OccupancyRayContext {
    openvdb::BoolGrid::Accessor *accessor;
    double ray_origin_axis;
    double model_min_axis;
    double voxel_size;
    int index_a_padded;
    int index_b_padded;
    int axis_size;
    enum occupancy_axis axis;
};


static int
occupancy_miss(struct application *UNUSED(application))
{
    return 0;
}


static int
occupancy_hit(struct application *application, struct partition *partition_head,
	      struct seg *UNUSED(segment))
{
    struct OccupancyRayContext *context =
	static_cast<struct OccupancyRayContext *>(application->a_uptr);
    openvdb::BoolGrid::Accessor &accessor = *context->accessor;

    for (struct partition *partition = partition_head->pt_forw;
	 partition != partition_head;
	 partition = partition->pt_forw) {
	double in_world = context->ray_origin_axis + partition->pt_inhit->hit_dist;
	double out_world = context->ray_origin_axis + partition->pt_outhit->hit_dist;
	int first_voxel = static_cast<int>(std::floor(
		(in_world - context->model_min_axis) / context->voxel_size)) + GRID_PADDING;
	int last_voxel = static_cast<int>(std::floor(
		(out_world - context->model_min_axis) / context->voxel_size)) + GRID_PADDING;

	if (first_voxel < GRID_PADDING)
	    first_voxel = GRID_PADDING;
	if (last_voxel >= context->axis_size - GRID_PADDING)
	    last_voxel = context->axis_size - GRID_PADDING_TOTAL;
	if (first_voxel > last_voxel)
	    continue;

	for (int axis_voxel = first_voxel; axis_voxel <= last_voxel; axis_voxel++) {
	    openvdb::Coord coordinate;
	    switch (context->axis) {
		case OCCUPANCY_AXIS_X:
		    coordinate = openvdb::Coord(axis_voxel, context->index_a_padded,
					context->index_b_padded);
		    break;
		case OCCUPANCY_AXIS_Y:
		    coordinate = openvdb::Coord(context->index_b_padded, axis_voxel,
					context->index_a_padded);
		    break;
		case OCCUPANCY_AXIS_Z:
		    coordinate = openvdb::Coord(context->index_a_padded,
					context->index_b_padded, axis_voxel);
		    break;
	    }
	    accessor.setValue(coordinate, true);
	}
    }

    return 1;
}


openvdb::BoolGrid::Ptr
bot_flood_occupancy_grid(struct rt_i *rtip, double voxel_size,
			 int *nx, int *ny, int *nz)
{
    if (!rtip || !nx || !ny || !nz || voxel_size <= 0.0)
	return nullptr;

    int model_voxels_x = static_cast<int>(std::ceil(
	    (rtip->mdl_max[X] - rtip->mdl_min[X]) / voxel_size));
    int model_voxels_y = static_cast<int>(std::ceil(
	    (rtip->mdl_max[Y] - rtip->mdl_min[Y]) / voxel_size));
    int model_voxels_z = static_cast<int>(std::ceil(
	    (rtip->mdl_max[Z] - rtip->mdl_min[Z]) / voxel_size));

    model_voxels_x = std::max(model_voxels_x, 1);
    model_voxels_y = std::max(model_voxels_y, 1);
    model_voxels_z = std::max(model_voxels_z, 1);

    *nx = model_voxels_x + GRID_PADDING_TOTAL;
    *ny = model_voxels_y + GRID_PADDING_TOTAL;
    *nz = model_voxels_z + GRID_PADDING_TOTAL;

    openvdb::BoolGrid::Ptr solid = openvdb::BoolGrid::create(false);
    openvdb::BoolGrid::Accessor accessor = solid->getAccessor();

    struct OccupancyRayContext context;
    context.accessor = &accessor;
    context.voxel_size = voxel_size;

    struct application application;
    RT_APPLICATION_INIT(&application);
    application.a_rt_i = rtip;
    application.a_hit = occupancy_hit;
    application.a_miss = occupancy_miss;
    application.a_onehit = 0;
    application.a_uptr = &context;

    context.axis = OCCUPANCY_AXIS_X;
    context.model_min_axis = rtip->mdl_min[X];
    context.axis_size = *nx;
    context.ray_origin_axis = rtip->mdl_min[X] - voxel_size;

    for (int z_index = 0; z_index < model_voxels_z; z_index++) {
	context.index_b_padded = z_index + GRID_PADDING;
	for (int y_index = 0; y_index < model_voxels_y; y_index++) {
	    context.index_a_padded = y_index + GRID_PADDING;
	    VSET(application.a_ray.r_pt,
		 context.ray_origin_axis,
		 rtip->mdl_min[Y] + (y_index + VOXEL_CENTER_OFFSET) * voxel_size,
		 rtip->mdl_min[Z] + (z_index + VOXEL_CENTER_OFFSET) * voxel_size);
	    VSET(application.a_ray.r_dir, 1.0, 0.0, 0.0);
	    rt_shootray(&application);
	}
    }

    context.axis = OCCUPANCY_AXIS_Y;
    context.model_min_axis = rtip->mdl_min[Y];
    context.axis_size = *ny;
    context.ray_origin_axis = rtip->mdl_min[Y] - voxel_size;

    for (int z_index = 0; z_index < model_voxels_z; z_index++) {
	context.index_a_padded = z_index + GRID_PADDING;
	for (int x_index = 0; x_index < model_voxels_x; x_index++) {
	    context.index_b_padded = x_index + GRID_PADDING;
	    VSET(application.a_ray.r_pt,
		 rtip->mdl_min[X] + (x_index + VOXEL_CENTER_OFFSET) * voxel_size,
		 context.ray_origin_axis,
		 rtip->mdl_min[Z] + (z_index + VOXEL_CENTER_OFFSET) * voxel_size);
	    VSET(application.a_ray.r_dir, 0.0, 1.0, 0.0);
	    rt_shootray(&application);
	}
    }

    context.axis = OCCUPANCY_AXIS_Z;
    context.model_min_axis = rtip->mdl_min[Z];
    context.axis_size = *nz;
    context.ray_origin_axis = rtip->mdl_min[Z] - voxel_size;

    for (int y_index = 0; y_index < model_voxels_y; y_index++) {
	context.index_b_padded = y_index + GRID_PADDING;
	for (int x_index = 0; x_index < model_voxels_x; x_index++) {
	    context.index_a_padded = x_index + GRID_PADDING;
	    VSET(application.a_ray.r_pt,
		 rtip->mdl_min[X] + (x_index + VOXEL_CENTER_OFFSET) * voxel_size,
		 rtip->mdl_min[Y] + (y_index + VOXEL_CENTER_OFFSET) * voxel_size,
		 context.ray_origin_axis);
	    VSET(application.a_ray.r_dir, 0.0, 0.0, 1.0);
	    rt_shootray(&application);
	}
    }

    return solid;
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
