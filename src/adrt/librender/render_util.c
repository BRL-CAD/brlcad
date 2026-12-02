/*                   R E N D E R _ U T I L . C
 * BRL-CAD / ADRT
 *
 * Copyright (c) 2007-2026 United States Government as represented by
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
/** @file librender/render_util.c
 *
 */

#include "render_util.h"
#include "adrt_struct.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "bu/malloc.h"
#include "vmath.h"


struct render_segment_s {
    adrt_mesh_t *mesh;
    uint8_t complete;
    TFLOAT thickness;
};


struct render_shotline_s {
    struct render_segment_s *seglist;
    point_t in_hit;
    uint32_t segnum;
    uint32_t segind;
};


/* Generate vector list for a spall cone given a reference angle (in degrees) */
void
render_util_spall_vec(vect_t dir, fastf_t angle, int vec_num, vect_t *vec_list) {
    vect_t vec;
    fastf_t radius, t;
    int i;

    /* Otherwise the cone would be twice the angle */
    angle *= 0.5;

    /* Figure out the rotation (azimuth) of the ray direction in the XY plane */
    VMOVE(vec, dir);
    vec[2] = 0;

    radius = sqrt(vec[0]*vec[0] + vec[1]*vec[1]);
    if (radius > TIE_PREC) {
	vec[0] /= radius;
	vec[1] /= radius;
    }

    vec[0] = vec[1] < 0 ? 360.0 - acos(vec[0])*RAD2DEG : acos(vec[0])*RAD2DEG;

    /* spread vec_num directions around the cone about 'dir' */
    for (i = 0; i < vec_num; i++) {
	t = angle * sin((i * 360.0 / vec_num) * DEG2RAD);
	vec_list[i][0] = cos((vec[0] + t) * DEG2RAD);
	vec_list[i][1] = sin((vec[0] + t) * DEG2RAD);

	t = angle * cos((i * 360.0 / vec_num) * DEG2RAD);
	vec_list[i][2] = cos(acos(dir[2]) + t * DEG2RAD);
    }
}


static void* shot_hit(struct tie_ray_s *ray, struct tie_id_s *id, struct tie_tri_s *tri, void *ptr) {
    adrt_mesh_t *mesh = (adrt_mesh_t *)(tri->ptr);
    struct render_shotline_s *shotline = (struct render_shotline_s *)ptr;
    uint32_t i;
    uint8_t found;

    /* Scan from segind to segnum to find a match */
    found = 0;
    for (i = shotline->segind; i < shotline->segnum; i++) {
	if (shotline->seglist[i].mesh == mesh) {
	    found = 1;
	    shotline->seglist[i].complete = 1;
	    shotline->seglist[i].thickness = sqrt(id->dist) - sqrt(shotline->seglist[i].thickness);

	    /* Advance to next !complete (test the bound before indexing so the
	     * array is never read one past the current segment) */
	    while (shotline->segind <= i && shotline->seglist[shotline->segind].complete)
		shotline->segind++;
	    break;
	}
    }

    if (!found) {
	/* Grow the shotline */
	shotline->seglist = (struct render_segment_s *)bu_realloc(shotline->seglist, (shotline->segnum + 1) * sizeof(struct render_segment_s), "Growing shotline in shot_hit");

	/* Assign */
	shotline->seglist[shotline->segnum].mesh = mesh;
	shotline->seglist[shotline->segnum].complete = 0;
	shotline->seglist[shotline->segnum].thickness = id->dist;

	/* In-hit */
	if (shotline->segnum == 0) {
	    VMOVE(shotline->in_hit, ray->dir);
	    VSCALE(shotline->in_hit,  shotline->in_hit,  id->dist);
	    VADD2(shotline->in_hit,  shotline->in_hit,  ray->pos);
	}

	/* Increment */
	shotline->segnum++;
    }

    return NULL;
}


void
render_util_shotline_list(struct tie_s *tie, struct tie_ray_s *ray, void **data, size_t *dlen) {
    struct tie_id_s id;
    struct render_shotline_s shotline;
    TIE_3 in_hit;
    uint32_t i;
    size_t c;

    shotline.seglist = NULL;
    shotline.segnum = 0;
    shotline.segind = 0;
    VSETALL(shotline.in_hit, 0.0);

    TIE_WORK(tie, ray, &id, shot_hit, &shotline);

    /* result length */
    *dlen = 0;

    /* in-hit */
    for (i = 0; i < 3; i++)
	in_hit.v[i] = (TFLOAT)shotline.in_hit[i];
    *data = bu_realloc(*data, sizeof(TIE_3), "render_util_shotline_list: Growing in-hit");
    memcpy(&((char *)*data)[*dlen], &in_hit, sizeof(TIE_3));
    *dlen = sizeof(TIE_3);

    /* number of segments */
    *data = bu_realloc(*data, *dlen + sizeof(uint32_t), "render_util_shotline_list: Growing segment count");
    memcpy(&((char *)*data)[*dlen], &shotline.segnum, sizeof(uint32_t));
    *dlen += sizeof(uint32_t);

    for (i = 0; i < shotline.segnum; i++) {
/*    printf("i: %d, complete: %d, thickness: %.3f, name: %s\n", i, shotline.seglist[i].complete, shotline.seglist[i].thickness, shotline.seglist[i].mesh->name); */
	c = strlen(shotline.seglist[i].mesh->name) + 1;

	/* Grow the data */
	*data = bu_realloc(*data, *dlen + 1 + c + sizeof(TFLOAT), "render_util_shotline_list");

	/* length of string */
	memcpy(&((char *)*data)[*dlen], &c, 1);
	*dlen += 1;

	/* string */
	memcpy(&((char *)*data)[*dlen], shotline.seglist[i].mesh->name, c);
	*dlen += c;

	/* thickness */
	memcpy(&((char *)*data)[*dlen], &shotline.seglist[i].thickness, sizeof(TFLOAT));
	*dlen += sizeof(TFLOAT);
    }

    /* Free shotline data */
    bu_free(shotline.seglist, "render_util_shotline_list: shotline data");
}


void
render_util_spall_list(struct tie_s *UNUSED(tie), struct tie_ray_s *UNUSED(ray), TFLOAT UNUSED(angle), void **UNUSED(data), size_t *UNUSED(dlen)) {
#if 0
    shotline_t shotline;
    struct tie_ray_s sray;
    struct tie_id_s id;
    int i, ind;
    unsigned char c;
    TIE_3 *vec_list, in, out;


    shotline.mesh_list = NULL;
    shotline.mesh_num = 0;

    VSET(shotline.in.v, 0, 0, 0);
    VSET(shotline.out.v, 0, 0, 0);

    /* Fire the center ray first */
    TIE_WORK(tie, ray, &id, shot_hit, &shotline);
    in = shotline.in;
    out = shotline.out;

    sray.pos = shotline.in;

    /* allocate memory for 32 spall rays */
    vec_list = (TIE_3 *)bu_malloc(32 * sizeof(TIE_3), "vec_list");
    if (!vec_list) {
	perror("vec_list");
	exit(1);
    }

    /* Fire the 32 spall rays from the first in-hit at full angle */
    render_util_spall_vec(ray->dir, angle, 32, vec_list);
    for (i = 0; i < 32; i++) {
	sray.dir = vec_list[i];
	TIE_WORK(tie, &sray, &id, shot_hit, &shotline);
    }

    /* Fire the 16 spall rays from the first in-hit at half angle */
    render_util_spall_vec(ray->dir, angle*0.5, 16, vec_list);
    for (i = 0; i < 16; i++) {
	sray.dir = vec_list[i];
	TIE_WORK(tie, &sray, &id, shot_hit, &shotline);
    }

    /* Fire the 12 spall rays from the first in-hit at quarter angle */
    render_util_spall_vec(ray->dir, angle*0.25, 12, vec_list);
    for (i = 0; i < 12; i++) {
	sray.dir = vec_list[i];
	TIE_WORK(tie, &sray, &id, shot_hit, &shotline);
    }

    bu_free(vec_list, "vec_list");

    shotline.in = in;
    shotline.out = out;

    ind = 0;

    *data = (void *)realloc(*data, 6*sizeof(TFLOAT) + sizeof(int));

    /* pack in hit */
    memcpy(&((char *)*data)[ind], &shotline.in, sizeof(TIE_3));
    ind += sizeof(TIE_3);

    /* pack out hit */
    memcpy(&((char *)*data)[ind], &shotline.out, sizeof(TIE_3));
    ind += sizeof(TIE_3);

    memcpy(&((char *)*data)[ind], &shotline.mesh_num, sizeof(int));
    ind += sizeof(int);

    for (i = 0; i < shotline.mesh_num; i++) {
	c = strlen(shotline.mesh_list[i]->name) + 1;

	*data = realloc(*data, ind + c + 2); /* 1 for length, 1 for null char */

	/* length */
	memcpy(&((char *)*data)[ind], &c, 1);
	ind += 1;

	/* name */
	memcpy(&((char *)*data)[ind], shotline.mesh_list[i]->name, c);
	ind += c;

/*    printf("hit[%d]: -%s-\n", i, shotline.mesh_list[i]->name); */
    }

    *dlen = ind;
#endif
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
