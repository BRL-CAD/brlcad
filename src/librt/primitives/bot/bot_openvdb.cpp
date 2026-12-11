/*                  B O T _ O P E N V D B . C P P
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
/** @file librt/primitives/bot/bot_openvdb.cpp
 *
 * OpenVDB utilities for librt BoT repair.
 *
 * Two building blocks support the repair entry point:
 *
 *  rt_bot_to_openvdb_sdf()        — BoT → OpenVDB signed-distance field
 *  rt_bot_from_openvdb_sdf()      — OpenVDB SDF → rt_bot_internal
 * See bot_openvdb.h for the private repair entry point.
 */

#include "common.h"

#include <cmath>
#include <algorithm>
#include <limits>

#include <openvdb/openvdb.h>
#include <openvdb/tools/MeshToVolume.h>
#include <openvdb/tools/VolumeToMesh.h>

#include "vmath.h"
#include "bg/trimesh.h"
#include "bu/malloc.h"
#include "bu/log.h"
#include "rt/geom.h"
#include "rt/primitives/bot.h"

#include "bot_openvdb.h"


/* -----------------------------------------------------------------------
 * botDataAdapter
 *
 * Adapts an rt_bot_internal for use with openvdb::tools::meshToVolume.
 * meshToVolume requires index-space points even when a grid transform is
 * supplied, so model coordinates must be converted using that transform.
 * ---------------------------------------------------------------------- */
struct botDataAdapter {
    struct rt_bot_internal *bot;
    const openvdb::math::Transform &transform;

    size_t polygonCount() const { return bot->num_faces; }
    size_t pointCount()   const { return bot->num_vertices; }
    size_t vertexCount(size_t /*polygon*/) const { return 3; }

    void getIndexSpacePoint(size_t n, size_t v, openvdb::Vec3d &pos) const {
	int idx = bot->faces[(n * 3) + v];
	pos[X] = bot->vertices[(idx * 3) + X];
	pos[Y] = bot->vertices[(idx * 3) + Y];
	pos[Z] = bot->vertices[(idx * 3) + Z];
	pos = transform.worldToIndex(pos);
    }

    botDataAdapter(struct rt_bot_internal *bip, const openvdb::math::Transform &xform)
	: bot(bip), transform(xform) {}
};


/* -----------------------------------------------------------------------
 * bot_to_sdf
 * ---------------------------------------------------------------------- */
static openvdb::FloatGrid::Ptr
rt_bot_to_openvdb_sdf(struct rt_bot_internal *bot, double voxel_size)
{
    if (!bot || !bot->vertices || !bot->faces || !bot->num_vertices || !bot->num_faces)
	return nullptr;

    for (size_t face = 0; face < bot->num_faces; face++) {
	for (size_t corner = 0; corner < ELEMENTS_PER_POINT; corner++) {
	    const int vertex = bot->faces[face * ELEMENTS_PER_POINT + corner];
	    if (vertex < 0 || static_cast<size_t>(vertex) >= bot->num_vertices)
		return nullptr;
	}
    }

    /* Auto-size relative to the bounding box diagonal. */
    if (voxel_size <= 0.0) {
	double xmin = bot->vertices[0], xmax = bot->vertices[0];
	double ymin = bot->vertices[1], ymax = bot->vertices[1];
	double zmin = bot->vertices[2], zmax = bot->vertices[2];
	for (size_t i = 1; i < bot->num_vertices; i++) {
	    double x = bot->vertices[i * 3 + X];
	    double y = bot->vertices[i * 3 + Y];
	    double z = bot->vertices[i * 3 + Z];
	    if (x < xmin) xmin = x; if (x > xmax) xmax = x;
	    if (y < ymin) ymin = y; if (y > ymax) ymax = y;
	    if (z < zmin) zmin = z; if (z > zmax) zmax = z;
	}
	double dx = xmax - xmin, dy = ymax - ymin, dz = zmax - zmin;
	double diag = std::sqrt(dx*dx + dy*dy + dz*dz);
	voxel_size = (diag > 0.0) ? (diag / 100.0) : 1.0;
    }

    /* Use a narrow band (3 voxels) for both sides.  Deep interior voxels
     * default to the background value (positive = exterior), which is
     * correct for surface extraction via volumeToMesh at isoValue 0. */
    const float exteriorBandWidth = 3.0f;
    const float interiorBandWidth = 3.0f;

    openvdb::initialize();

    openvdb::math::Transform::Ptr xform =
	openvdb::math::Transform::createLinearTransform(voxel_size);
    struct botDataAdapter bda(bot, *xform);

    return openvdb::tools::meshToVolume<openvdb::FloatGrid>(
	bda, *xform, exteriorBandWidth, interiorBandWidth);
}


/* -----------------------------------------------------------------------
 * sdf_to_bot
 *
 * Uses the class-based VolumeToMesh (rather than the volumeToMesh free
 * function) so that relaxDisorientedTriangles=true is in effect.  That
 * flag lets the mesher flip locally mis-oriented triangles at concave
 * surface pockets, giving marginally cleaner output at essentially zero
 * extra cost.  The output is otherwise identical to the free function at
 * the same isovalue/adaptivity settings.
 * ---------------------------------------------------------------------- */
static struct rt_bot_internal *
rt_bot_from_openvdb_sdf(openvdb::FloatGrid::Ptr grid, double adaptivity)
{
    if (!grid)
	return NULL;

    if (adaptivity < 0.0) adaptivity = 0.0;
    if (adaptivity > 1.0) adaptivity = 1.0;

    openvdb::tools::VolumeToMesh mesher(/*isovalue=*/0.0, adaptivity,
					/*relaxDisorientedTriangles=*/true);
    mesher(*grid);

    size_t n_points = mesher.pointListSize();
    size_t n_pools  = mesher.polygonPoolListSize();

    if (n_points == 0 || n_pools == 0)
	return NULL;

    const openvdb::tools::PointList       &points = mesher.pointList();
    const openvdb::tools::PolygonPoolList &pools  = mesher.polygonPoolList();

    /* Count total faces across all polygon pools.
     * Each quad is split into two triangles. */
    size_t n_tris = 0;
    for (size_t p = 0; p < n_pools; p++)
	n_tris += pools[p].numTriangles() + pools[p].numQuads() * 2;

    if (n_tris == 0)
	return NULL;

    struct rt_bot_internal *obot;
    BU_GET(obot, struct rt_bot_internal);
    obot->magic        = RT_BOT_INTERNAL_MAGIC;
    obot->mode         = RT_BOT_SOLID;
    obot->orientation  = RT_BOT_CCW;
    obot->thickness    = NULL;
    obot->face_mode    = (struct bu_bitv *)NULL;
    obot->bot_flags    = 0;
    obot->normals      = NULL;
    obot->face_normals = NULL;
    obot->num_normals  = 0;
    obot->num_face_normals = 0;
    obot->uvs          = NULL;
    obot->face_uvs     = NULL;
    obot->num_uvs      = 0;
    obot->num_face_uvs = 0;

    obot->num_vertices = n_points;
    obot->vertices = (fastf_t *)bu_malloc(n_points * 3 * sizeof(fastf_t),
					  "sdf_to_bot vertices");
    for (size_t i = 0; i < n_points; i++) {
	obot->vertices[i * 3 + X] = points[i].x();
	obot->vertices[i * 3 + Y] = points[i].y();
	obot->vertices[i * 3 + Z] = points[i].z();
    }

    obot->num_faces = n_tris;
    obot->faces = (int *)bu_malloc(n_tris * 3 * sizeof(int), "sdf_to_bot faces");

    /* Walk each polygon pool, emitting triangles then splitting quads. */
    size_t fidx = 0;
    for (size_t p = 0; p < n_pools; p++) {
	const openvdb::tools::PolygonPool &pool = pools[p];

	for (size_t i = 0; i < pool.numTriangles(); i++) {
	    const openvdb::Vec3I &tri = pool.triangle(i);
	    obot->faces[fidx * 3 + X] = tri.x();
	    obot->faces[fidx * 3 + Y] = tri.y();
	    obot->faces[fidx * 3 + Z] = tri.z();
	    fidx++;
	}

	/* Split each quad into two triangles: (q0,q1,q2) and (q0,q2,q3). */
	for (size_t i = 0; i < pool.numQuads(); i++) {
	    const openvdb::Vec4I &q = pool.quad(i);
	    obot->faces[fidx * 3 + X] = q[0];
	    obot->faces[fidx * 3 + Y] = q[1];
	    obot->faces[fidx * 3 + Z] = q[2];
	    fidx++;
	    obot->faces[fidx * 3 + X] = q[0];
	    obot->faces[fidx * 3 + Y] = q[2];
	    obot->faces[fidx * 3 + Z] = q[3];
	    fidx++;
	}
    }

    return obot;
}


/* -----------------------------------------------------------------------
 * bot_openvdb_repair
 *
 * Attempt to repair a non-manifold solid BoT using the OpenVDB level-set
 * pipeline.  Converts the mesh to a signed-distance field and extracts a
 * guaranteed-manifold mesh from the 0-isovalue surface.
 *
 * Validates the result: checks that it is manifold and outward-facing.
 *
 * Returns a new rt_bot_internal on success, NULL on failure.
 * Caller is responsible for freeing the returned bot.
 * ---------------------------------------------------------------------- */
struct rt_bot_internal *
rt_bot_openvdb_repair(struct rt_bot_internal *bot, double voxel_size)
{
    openvdb::FloatGrid::Ptr grid = rt_bot_to_openvdb_sdf(bot, voxel_size);
    if (!grid) {
	bu_log("bot_openvdb_repair: meshToVolume failed\n");
	return NULL;
    }

    /* Full voxel resolution (adaptivity=0) preserves shape best for repair. */
    struct rt_bot_internal *cand = rt_bot_from_openvdb_sdf(grid, 0.0);
    if (!cand || cand->num_faces == 0) {
	bu_log("bot_openvdb_repair: volumeToMesh produced no faces\n");
	if (cand) {
	    rt_bot_internal_free(cand);
	    BU_PUT(cand, struct rt_bot_internal);
	}
	return NULL;
    }

    /* Validate: the result must be manifold. */
    if (cand->num_vertices > (size_t)std::numeric_limits<int>::max() ||
	    cand->num_faces > (size_t)std::numeric_limits<int>::max() ||
	    !bg_trimesh_manifold_accepted((int)cand->num_vertices,
		(int)cand->num_faces, cand->vertices, cand->faces)) {
	bu_log("bot_openvdb_repair: result is not manifold (unexpected)\n");
	rt_bot_internal_free(cand);
	BU_PUT(cand, struct rt_bot_internal);
	return NULL;
    }

    /* Certification does not determine which side of the surface is outward.
     * Reuse the BoT orientation check before correcting the winding. */
    const int inside_out = rt_bot_inside_out(cand);
    if (inside_out < 0) {
	bu_log("bot_openvdb_repair: could not determine result orientation\n");
	rt_bot_internal_free(cand);
	BU_PUT(cand, struct rt_bot_internal);
	return NULL;
    }
    if (inside_out > 0) {
	bu_log("bot_openvdb_repair: result is inside-out; flipping winding order\n");
	rt_bot_flip(cand);
    }

    return cand;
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
