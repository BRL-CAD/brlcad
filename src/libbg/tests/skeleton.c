/*                      S K E L E T O N . C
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

#include "common.h"

#include <string.h>
#include "bu/app.h"
#include "bg/trimesh.h"

int
main(int UNUSED(argc), char **argv)
{
    bu_setprogname(argv[0]);
    /* A T-shaped ribbon has a junction even though the input has
     * no corresponding junction vertex or volumetric interior. */
    enum { arm = 12, across = 2*arm+2, nv = 2*(across+arm), nf = nv-2 };
    point_t points[nv+1];
    int faces[3*nf];
    struct bg_skeleton a = BG_SKELETON_INIT;
    for (int i = 0; i < nv; i += 2) {
	int row = i/2;
	int prev = i-2, next = i-1;
	if (row < across) {
	    VSET(points[i], row, 0, 0);
	    VSET(points[i+1], row, 1, 0);
	} else {
	    VSET(points[i], arm, row-across+2, 0);
	    VSET(points[i+1], arm+1, row-across+2, 0);
	    if (row == across) {
		prev = 2*arm+1;
		next = prev+2;
	    }
	}
	if (i) {
	    if (row < across) {
		VSET(faces + 3*(i-2), prev, i, i+1);
		VSET(faces + 3*(i-1), prev, i+1, next);
	    } else {
		VSET(faces + 3*(i-2), prev, i+1, i);
		VSET(faces + 3*(i-1), prev, next, i+1);
	    }
	}
    }
    VSETALL(points[nv], 0);
    struct bg_skeleton b = BG_SKELETON_INIT;
    int ret = 1, junction = 0;
    if (bg_trimesh_skeletonize(&a, faces, nf, points, nv) || a.node_count < 3 ||
	    bg_trimesh_skeletonize(&b, faces, nf, points, nv) || a.node_count != b.node_count ||
	    memcmp(a.owner, b.owner, nv*sizeof(int)) ||
	    memcmp(a.radii, b.radii, a.node_count*sizeof(fastf_t)) ||
	    memcmp(a.nodes, b.nodes, a.node_count*sizeof(point_t)) ||
	    memcmp(a.offsets, b.offsets, (a.node_count+1)*sizeof(size_t)) ||
	    !a.offsets[a.node_count] || memcmp(a.neighbors, b.neighbors, a.offsets[a.node_count]*sizeof(int)))
	goto done;
    for (int i = 0; i < nv; ++i)
	if (a.owner[i] < 0 || (size_t)a.owner[i] >= a.node_count)
	    goto done;
    for (size_t i = 0; i < a.node_count; ++i) {
	if (!ZERO(a.nodes[i][Z]) || a.nodes[i][X] < 0 || a.nodes[i][X] > across-1 ||
		a.nodes[i][Y] < 0 || a.nodes[i][Y] > arm+1 || !(a.radii[i] >= 0))
	    goto done;
	if (a.offsets[i+1] - a.offsets[i] >= 3)
	    junction = 1;
	for (size_t j = a.offsets[i]; j < a.offsets[i+1]; ++j) {
	    int n = a.neighbors[j];
	    if (n < 0 || (size_t)n >= a.node_count || i == (size_t)n)
		goto done;
	    size_t k = a.offsets[n];
	    while (k < a.offsets[n+1] && a.neighbors[k] != (int)i)
		++k;
	    if (k == a.offsets[n+1])
		goto done;
	}
    }
    bg_skeleton_free(&a);
    if (!junction || a.node_count || a.owner || a.radii || a.nodes || a.offsets || a.neighbors ||
	    !bg_trimesh_skeletonize(&a, faces, nf, points, nv+1))
	goto done;
    faces[0] = -1;
    if (bg_trimesh_skeletonize(&a, faces, nf, points, nv) == -1)
	ret = 0;
done:
    bg_skeleton_free(&a);
    bg_skeleton_free(&b);
    return ret;
}
