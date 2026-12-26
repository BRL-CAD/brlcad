/*                          A R B 8 . C
 * BRL-CAD
 *
 * Copyright (c) 1985-2026 United States Government as represented by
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
/** @addtogroup primitives */
/** @{ */
/** @file primitives/arb8/arb8.c
 *
 * Intersect a ray with an Arbitrary Polyhedron with as many as 8
 * vertices.
 *
 * An ARB is a volume bounded by 4 (pyramid), 5 (wedge), or 6 (box)
 * planes.  Traditionally, this analysis depended on the properties of
 * objects with convex hulls, but support was extended to include
 * concave definitions as well (as a special case).  For convex, the
 * following applies:
 *
 * Let the ray in question be defined such that any point X on the ray
 * may be expressed as X = P + k D.  Intersect the ray with each of
 * the planes bounding the ARB as discussed above, and record the
 * values of the parametric distance k along the ray.
 *
 * With outward pointing normal vectors, note that the ray enters the
 * half-space defined by a plane when D cdot N < 0, is parallel to the
 * plane when D cdot N = 0, and exits otherwise.  Find the entry point
 * farthest away from the starting point bold P, i.e.  it has the
 * largest value of k among the entry points.  The ray enters the
 * solid at this point.  Similarly, find the exit point closest to
 * point P, i.e. it has the smallest value of k among the exit points.
 * The ray exits the solid here.
 *
 * This algorithm is due to Cyrus & Beck, USAF.
 *
 */

#include "common.h"

#include <float.h>
#include <stddef.h>
#include <math.h>
#include <string.h>
#include <stdbool.h>
#include "bio.h"

#include "bu/parallel.h"
#include "bu/cv.h"
#include "vmath.h"
#include "bn.h"
#include "bg.h"
#include "bg/tri_tri.h"
#include "nmg.h"
#include "rt/db4.h"
#include "rt/geom.h"
#include "raytrace.h"

#include "../../librt_private.h"


#define RT_SLOPPY_DOT_TOL 0.0087 /* inspired by RT_DOT_TOL, but less tight (.5 deg) */


/* Optionally, one of these for each face.  (Lazy evaluation) */
struct oface {
    fastf_t arb_UVorig[3];	/* origin of UV coord system */
    fastf_t arb_U[3];		/* unit U vector (along B-A) */
    fastf_t arb_V[3];		/* unit V vector (perp to N and U) */
    fastf_t arb_Ulen;		/* length of U basis (for du) */
    fastf_t arb_Vlen;		/* length of V basis (for dv) */
};


/* One of these for each face */
struct aface {
    fastf_t A[3];		/* "A" point */
    plane_t peqn;		/* Plane equation, unit normal */
};


/* One of these for each ARB, custom allocated to size */
struct arb_specific {
    int arb_nmfaces;		/* number of faces */
    struct oface *arb_opt;	/* pointer to optional info */
    struct aface arb_face[6];	/* May really be up to [6] faces */
};


/* These hold temp values for the face being prep'ed */
struct prep_arb {
    vect_t pa_center;		/* center point */
    int pa_faces;		/* Number of faces done so far */
    int pa_npts[6];		/* # of points on face's plane */
    int pa_pindex[4][6];	/* subscr in arbi_pt[] */
    int pa_clockwise[6];	/* face normal was flipped */
    struct aface pa_face[6];	/* required face info work area */
    struct oface pa_opt[6];	/* optional face info work area */
    /* These elements must be initialized before using */
    fastf_t pa_tol_sq;		/* points-are-equal tol sq */
    int pa_doopt;		/* compute pa_opt[] stuff */
};


/*
 * Layout of arb in input record.
 * Points are listed in "clockwise" order,
 * to make proper outward-pointing face normals.
 * (Although the cross product wants counter-clockwise order)
 */
struct arb_info {
    const char *ai_title;
    int ai_sub[4];
};


static const struct arb_info rt_arb_info[6] = {
    { "1234", {3, 2, 1, 0} },	/* "bottom" face */
    { "8765", {4, 5, 6, 7} },	/* "top" face */
    { "1485", {4, 7, 3, 0} },
    { "2673", {2, 6, 5, 1} },
    { "1562", {1, 5, 4, 0} },
    { "4378", {7, 6, 2, 3} }
};


/* division of an arb8 into 6 arb4s */
static const int farb4[6][4] = {
    {0, 1, 2, 4},
    {4, 5, 6, 1},
    {1, 2, 6, 4},
    {0, 2, 3, 4},
    {4, 6, 7, 2},
    {2, 3, 7, 4},
};


/* ARB vertices */
const short int rt_arb_vertices[5][24] = {
    { 1, 2, 3, 0, 1, 2, 4, 0, 2, 3, 4, 0, 1, 3, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0 }, /* arb4 */
    { 1, 2, 3, 4, 1, 2, 5, 0, 2, 3, 5, 0, 3, 4, 5, 0, 1, 4, 5, 0, 0, 0, 0, 0 }, /* arb5 */
    { 1, 2, 3, 4, 2, 3, 6, 5, 1, 5, 6, 4, 1, 2, 5, 0, 3, 4, 6, 0, 0, 0, 0, 0 }, /* arb6 */
    { 1, 2, 3, 4, 5, 6, 7, 0, 1, 4, 5, 0, 2, 3, 7, 6, 1, 2, 6, 5, 4, 3, 7, 5 }, /* arb7 */
    { 1, 2, 3, 4, 5, 6, 7, 8, 1, 5, 8, 4, 2, 3, 7, 6, 1, 2, 6, 5, 4, 3, 7, 8 }  /* arb8 */
};

/* planes to define ARB vertices */
static const int rt_arb_planes[5][24] = {
    {0, 1, 3, 0, 1, 2, 0, 2, 3, 0, 1, 3, 1, 2, 3, 1, 2, 3, 1, 2, 3, 1, 2, 3},	/* ARB4 */
    {0, 1, 4, 0, 1, 2, 0, 2, 3, 0, 3, 4, 1, 2, 4, 1, 2, 4, 1, 2, 4, 1, 2, 4},	/* ARB5 */
    {0, 2, 3, 0, 1, 3, 0, 1, 4, 0, 2, 4, 1, 2, 3, 1, 2, 3, 1, 2, 4, 1, 2, 4},	/* ARB6 */
    {0, 2, 4, 0, 3, 4, 0, 3, 5, 0, 2, 5, 1, 4, 5, 1, 3, 4, 1, 3, 5, 1, 2, 4},	/* ARB7 */
    {0, 2, 4, 0, 3, 4, 0, 3, 5, 0, 2, 5, 1, 2, 4, 1, 3, 4, 1, 3, 5, 1, 2, 5},	/* ARB8 */
};


#define ARB_AO(_t, _a, _i) offsetof(_t, _a) + sizeof(point_t) * _i + sizeof(point_t) / ELEMENTS_PER_POINT * X

EXTERNCPP const struct bu_structparse rt_arb_parse[] = {
    { "%f", 3, "V1", ARB_AO(struct rt_arb_internal, pt, 0), BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    { "%f", 3, "V2", ARB_AO(struct rt_arb_internal, pt, 1), BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    { "%f", 3, "V3", ARB_AO(struct rt_arb_internal, pt, 2), BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    { "%f", 3, "V4", ARB_AO(struct rt_arb_internal, pt, 3), BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    { "%f", 3, "V5", ARB_AO(struct rt_arb_internal, pt, 4), BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    { "%f", 3, "V6", ARB_AO(struct rt_arb_internal, pt, 5), BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    { "%f", 3, "V7", ARB_AO(struct rt_arb_internal, pt, 6), BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    { "%f", 3, "V8", ARB_AO(struct rt_arb_internal, pt, 7), BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    { {'\0', '\0', '\0', '\0'}, 0, (char *)NULL, 0, BU_STRUCTPARSE_FUNC_NULL, NULL, NULL }
};


const short local_arb6_edge_vertex_mapping[10][2] = {
    {0, 1},	/* edge 12 */
    {1, 2},	/* edge 23 */
    {2, 3},	/* edge 34 */
    {0, 3},	/* edge 14 */
    {0, 4},	/* edge 15 */
    {1, 4},	/* edge 25 */
    {2, 7},	/* edge 36 */
    {3, 7},	/* edge 46 */
    {4, 4},	/* point 5 */
    {7, 7},	/* point 6 */
};


const short local_arb4_edge_vertex_mapping[6][2] = {
    {0, 1},	/* edge 12 */
    {1, 2},	/* edge 23 */
    {2, 0},	/* edge 31 */
    {0, 4},	/* edge 14 */
    {1, 4},	/* edge 24 */
    {2, 4},	/* edge 34 */
};


static void arb_build_equiv_pts(const struct rt_arb_internal *, fastf_t, int [8]);


#ifdef USE_OPENCL
/* largest data members first */
struct clt_arb_specific {
    cl_double arb_peqns[4*6];
    cl_int arb_nmfaces;
    /* FIXME: need support for convex! */
};

size_t
clt_arb_pack(struct bu_pool *pool, struct soltab *stp)
{
    struct arb_specific *arb =
	(struct arb_specific *)stp->st_specific;
    struct clt_arb_specific *args;

    const struct aface *afp;
    cl_int j;

    const size_t size = sizeof(*args);
    args = (struct clt_arb_specific*)bu_pool_alloc(pool, 1, size);

    for (afp = &arb->arb_face[j=0]; j < 6; j++, afp++) {
	HMOVE(args->arb_peqns+4*j, afp->peqn);
    }
    args->arb_nmfaces = arb->arb_nmfaces;
    return size;
}
#endif /* USE_OPENCL */



int
rt_arb_get_cgtype(
    int *cgtype,
    struct rt_arb_internal *arb,
    const struct bn_tol *tol,
    int *uvec, /* array of indexes to unique points in arb->pt[] */
    int *svec) /* array of indexes to like points in arb->pt[] */
{
    register int i, j;
    int numuvec, unique;
    int si = 2;         /* working index into svec */
    int dup_list = 0;   /* index for the first two entries in svec */
    int idx = 1;        /* index to the beginning of a list of duplicate vertices in svec,
			 * compared against si to determine length of list */
    RT_ARB_CK_MAGIC(arb);
    BN_CK_TOL(tol);

    svec[0] = svec[1] = 0;
    /* compare each point against every other point
     * to find duplicates */
    for (i = 0; i < 7; i++) {
	unique = 1;
	/* store possible duplicate point,
	 * will be overwritten if no duplicate is found */
	svec[si] = i;
	for (j = i + 1; j < 8; j++) {
	    /* check if points are "equal" */
	    if (VNEAR_EQUAL(arb->pt[i], arb->pt[j], tol->dist)) {
		if (si >= 10) break;	/* too many equal points - can't write past array size */
		svec[++si] = j;
		unique = 0;
	    }
	}
	if (!unique) {
	    /* record length */
	    svec[dup_list] = si - idx;

	    /* arb5 only has one set of duplicates, end early */
	    if (si == 5 && svec[5] >= 6) break;
	    /* second list of duplicates, done looking */
	    if (dup_list) break;

	    /* remember the current index so we can compare
	     * the new value of si to it later */
	    idx = si++;
	    dup_list = 1;
	}
    }

    /* mark invalid entries */
    for (i = svec[0] + svec[1] + 2; i < 11; i++) {
	svec[i] = -1;
    }

    /* find the unique points */
    numuvec = 0;
    for (i = 0; i < 8; i++) {
	unique = 1;
	for (j = 2; j < svec[0] + svec[1] + 2; j++) {
	    if (i == svec[j]) {
		unique = 0;
		break;
	    }
	}
	if (unique) {
	    uvec[numuvec++] = i;
	}
    }

    /* Figure out what kind of ARB this is */
    switch (numuvec) {
	case 8:
	    *cgtype = ARB8;     /* ARB8 */
	    break;

	case 6:
	    *cgtype = ARB7;     /* ARB7 */
	    break;

	case 4:
	    if (svec[0] == 2)
		*cgtype = ARB6; /* ARB6 */
	    else
		*cgtype = ARB5; /* ARB5 */
	    break;

	case 2:
	    *cgtype = ARB4;     /* ARB4 */
	    break;

	default:
	    bu_log("rt_arb_get_cgtype: bad number of unique vectors (%d)\n",
		   numuvec);
	    return 0;
    }
    return numuvec;
}


int
rt_arb_std_type(const struct rt_db_internal *ip, const struct bn_tol *tol)
{
    struct rt_arb_internal *arb;
    int uvec[8], svec[11];
    int cgtype = 0;

    RT_CK_DB_INTERNAL(ip);
    BN_CK_TOL(tol);

    if (ip->idb_type != ID_ARB8) bu_bomb("rt_arb_std_type: not ARB!\n");

    arb = (struct rt_arb_internal *)ip->idb_ptr;
    RT_ARB_CK_MAGIC(arb);

    /* return rt_arb_get_cgtype(...); causes segfault in bk_mk_plane_3pts() when
     * using analyze command */
    if (rt_arb_get_cgtype(&cgtype, arb, tol, uvec, svec) == 0)
	return 0;

    return cgtype;
}


int
rt_arb_edit_topology_get(struct rt_arb_edit_topology *topology,
	const struct rt_db_internal *ip, const struct bn_tol *tol)
{
    enum { ARB_EDIT_TYPE_COUNT = ARB8 - ARB4 + 1 };
    static const int vertex_storage[ARB_EDIT_TYPE_COUNT][RT_ARB_EDIT_MAX_VERTICES] = {
	{0, 1, 2, 4, -1, -1, -1, -1},
	{0, 1, 2, 3, 4, -1, -1, -1},
	{0, 1, 2, 3, 4, 6, -1, -1},
	{0, 1, 2, 3, 4, 5, 6, -1},
	{0, 1, 2, 3, 4, 5, 6, 7}
    };
    static const int vertex_counts[ARB_EDIT_TYPE_COUNT] = {4, 5, 6, 7, 8};
    static const int movable_faces[ARB_EDIT_TYPE_COUNT][RT_ARB_EDIT_MAX_FACES] = {
	{1, 1, 1, 1, 0, 0},
	{1, 1, 1, 1, 1, 0},
	{1, 1, 1, 1, 1, 0},
	{1, 0, 0, 1, 0, 0},
	{1, 1, 1, 1, 1, 1}
    };
    static const short arb8_edges[12][2] = arb8_edge_vertex_mapping;
    static const short arb7_edges[12][2] = arb7_edge_vertex_mapping;
    static const short arb5_edges[9][2] = arb5_edge_vertex_mapping;
    const short (*editable_edges)[2] = NULL;
    int editable_edge_count = 0;
    int storage_to_topology[RT_ARB_EDIT_MAX_VERTICES];
    const int arb_faces[ARB_EDIT_TYPE_COUNT]
	[RT_ARB_EDIT_MAX_FACES * RT_ARB_EDIT_MAX_FACE_VERTICES] = rt_arb_faces;

    if (!topology || !ip || !tol || ip->idb_type != ID_ARB8 ||
	!ip->idb_ptr)
	return BRLCAD_ERROR;
    RT_CK_DB_INTERNAL(ip);
    BN_CK_TOL(tol);
    const struct rt_arb_internal *arb =
	(const struct rt_arb_internal *)ip->idb_ptr;
    RT_ARB_CK_MAGIC(arb);

    memset(topology, 0, sizeof(*topology));
    topology->arb_type = rt_arb_std_type(ip, tol);
    if (topology->arb_type < ARB4 || topology->arb_type > ARB8)
	return BRLCAD_ERROR;
    const int type_index = topology->arb_type - ARB4;
    topology->vertex_count = vertex_counts[type_index];
    for (int i = 0; i < RT_ARB_EDIT_MAX_VERTICES; i++)
	storage_to_topology[i] = -1;
    for (int i = 0; i < topology->vertex_count; i++) {
	const int storage = vertex_storage[type_index][i];
	topology->vertices[i].topology_index = i;
	topology->vertices[i].edit_index = storage;
	topology->vertices[i].label = i + 1;
	storage_to_topology[storage] = i;
    }
    for (int storage = 0; storage < RT_ARB_EDIT_MAX_VERTICES; storage++) {
	if (storage_to_topology[storage] >= 0)
	    continue;
	for (int vertex = 0; vertex < topology->vertex_count; vertex++) {
	    const int canonical = topology->vertices[vertex].edit_index;
	    if (VNEAR_EQUAL(arb->pt[storage], arb->pt[canonical], tol->dist)) {
		storage_to_topology[storage] = vertex;
		break;
	    }
	}
    }

    for (int face_index = 0; face_index < RT_ARB_EDIT_MAX_FACES;
	face_index++) {
	const int *raw_face = &arb_faces[type_index][face_index * 4];
	if (raw_face[0] < 0)
	    continue;
	struct rt_arb_edit_face *face =
	    &topology->faces[topology->face_count];
	face->edit_index = face_index;
	face->movable = movable_faces[type_index][face_index];
	face->rotatable = 1;
	for (int vertex_index = 0;
	    vertex_index < RT_ARB_EDIT_MAX_FACE_VERTICES; vertex_index++) {
	    const int dense = raw_face[vertex_index] >= 0 &&
		raw_face[vertex_index] < RT_ARB_EDIT_MAX_VERTICES ?
		storage_to_topology[raw_face[vertex_index]] : -1;
	    if (dense < 0)
		continue;
	    int duplicate = 0;
	    for (int prior = 0; prior < face->vertex_count; prior++) {
		if (face->vertices[prior] == dense) {
		    duplicate = 1;
		    break;
		}
	    }
	    if (!duplicate)
		face->vertices[face->vertex_count++] = dense;
	}
	if (face->vertex_count >= 3)
	    topology->face_count++;
    }

    for (int face_index = 0; face_index < topology->face_count;
	face_index++) {
	const struct rt_arb_edit_face *face = &topology->faces[face_index];
	for (int vertex_index = 0; vertex_index < face->vertex_count;
	    vertex_index++) {
	    int vertex0 = face->vertices[vertex_index];
	    int vertex1 = face->vertices[(vertex_index + 1) % face->vertex_count];
	    if (vertex0 == vertex1)
		continue;
	    if (vertex0 > vertex1) {
		const int swap = vertex0;
		vertex0 = vertex1;
		vertex1 = swap;
	    }
	    int found = 0;
	    for (int edge_index = 0; edge_index < topology->edge_count;
		edge_index++) {
		if (topology->edges[edge_index].vertices[0] == vertex0 &&
		    topology->edges[edge_index].vertices[1] == vertex1) {
		    found = 1;
		    break;
		}
	    }
	    if (found || topology->edge_count >= RT_ARB_EDIT_MAX_EDGES)
		continue;
	    struct rt_arb_edit_edge *edge =
		&topology->edges[topology->edge_count++];
	    edge->vertices[0] = vertex0;
	    edge->vertices[1] = vertex1;
	    edge->edit_index = -1;
	}
    }

    switch (topology->arb_type) {
	case ARB8:
	    editable_edges = arb8_edges;
	    editable_edge_count = sizeof(arb8_edges) / sizeof(arb8_edges[0]);
	    break;
	case ARB7:
	    editable_edges = arb7_edges;
	    editable_edge_count = 11;
	    break;
	case ARB6:
	    editable_edges = local_arb6_edge_vertex_mapping;
	    editable_edge_count = 8;
	    break;
	case ARB5:
	    editable_edges = arb5_edges;
	    editable_edge_count = 8;
	    break;
	default:
	    break;
    }
    for (int edit_index = 0; edit_index < editable_edge_count; edit_index++) {
	int vertex0 = storage_to_topology[editable_edges[edit_index][0]];
	int vertex1 = storage_to_topology[editable_edges[edit_index][1]];
	if (vertex0 < 0 || vertex1 < 0 || vertex0 == vertex1)
	    continue;
	if (vertex0 > vertex1) {
	    const int swap = vertex0;
	    vertex0 = vertex1;
	    vertex1 = swap;
	}
	for (int edge_index = 0; edge_index < topology->edge_count;
	    edge_index++) {
	    if (topology->edges[edge_index].vertices[0] == vertex0 &&
		topology->edges[edge_index].vertices[1] == vertex1) {
		topology->edges[edge_index].edit_index = edit_index;
		break;
	    }
	}
    }

    return BRLCAD_OK;
}


void
rt_arb_centroid(point_t *cent, const struct rt_db_internal *ip)
{
    struct rt_arb_internal *aip;
    struct bn_tol tmp_tol;
    vect_t sum = VINIT_ZERO;
    int equiv_pts[8];
    int unique_count = 0;
    int i;

    if (!cent || !ip)
	return;
    aip = (struct rt_arb_internal *)ip->idb_ptr;
    RT_ARB_CK_MAGIC(aip);

    tmp_tol.magic = BN_TOL_MAGIC;
    tmp_tol.dist = 0.0001; /* to get old behavior of rt_arb_std_type() */
    tmp_tol.dist_sq = tmp_tol.dist * tmp_tol.dist;
    tmp_tol.perp = 1e-5;
    tmp_tol.para = 1 - tmp_tol.perp;

    arb_build_equiv_pts(aip, tmp_tol.dist_sq, equiv_pts);
    for (i = 0; i < 8; i++) {
	if (equiv_pts[i] != i)
	    continue;
	VADD2(sum, sum, aip->pt[i]);
	unique_count++;
    }

    if (unique_count > 0)
	VSCALE(*cent, sum, 1.0 / unique_count);
}


/**
 * Add another point to a struct arb_specific, checking for unique
 * pts.  The first two points are easy.  The third one triggers most
 * of the plane calculations, and forth and subsequent ones are merely
 * checked for validity.
 *
 * Returns -
 * 0 point was accepted
 * -1 point was rejected
 */
static int
rt_arb_add_pnt(register pointp_t point, const char *title, struct prep_arb *pap, int ptno, const char *name)


/* current point # on face */

{
    vect_t work;
    vect_t P_A;		/* new point minus A */
    fastf_t f;
    register struct aface *afp;
    register struct oface *ofp;

    afp = &pap->pa_face[pap->pa_faces];
    ofp = &pap->pa_opt[pap->pa_faces];

    /* The first 3 points are treated differently */
    switch (ptno) {
	case 0:
	    VMOVE(afp->A, point);
	    if (pap->pa_doopt) {
		VMOVE(ofp->arb_UVorig, point);
	    }
	    return 0;				/* OK */
	case 1:
	    VSUB2(ofp->arb_U, point, afp->A);	/* B-A */
	    f = MAGNITUDE(ofp->arb_U);
	    if (ZERO(f)) {
		return -1;			/* BAD */
	    }
	    ofp->arb_Ulen = f;
	    f = 1/f;
	    VSCALE(ofp->arb_U, ofp->arb_U, f);
	    /* Note that arb_U is used to build N, below */
	    return 0;				/* OK */
	case 2:
	    VSUB2(P_A, point, afp->A);	/* C-A */
	    /* Pts are given clockwise, so reverse terms of cross prod. */
	    /* peqn = (C-A)x(B-A), which points inwards */
	    VCROSS(afp->peqn, P_A, ofp->arb_U);
	    /* Check for co-linear, i.e., |(B-A)x(C-A)| ~= 0 */
	    f = MAGNITUDE(afp->peqn);
	    if (NEAR_ZERO(f, RT_SLOPPY_DOT_TOL)) {
		return -1;			/* BAD */
	    }
	    f = 1/f;
	    VSCALE(afp->peqn, afp->peqn, f);

	    if (pap->pa_doopt) {
		/*
		 * Get vector perp. to AB in face of plane ABC.
		 * Scale by projection of AC, make this V.
		 */
		VCROSS(work, afp->peqn, ofp->arb_U);
		VUNITIZE(work);
		f = VDOT(work, P_A);
		VSCALE(ofp->arb_V, work, f);
		f = MAGNITUDE(ofp->arb_V);
		ofp->arb_Vlen = f;
		f = 1/f;
		VSCALE(ofp->arb_V, ofp->arb_V, f);

		/* Check for new Ulen */
		VSUB2(P_A, point, ofp->arb_UVorig);
		f = VDOT(P_A, ofp->arb_U);
		if (f > ofp->arb_Ulen) {
		    ofp->arb_Ulen = f;
		} else if (f < 0.0) {
		    VJOIN1(ofp->arb_UVorig, ofp->arb_UVorig, f,
			   ofp->arb_U);
		    ofp->arb_Ulen += (-f);
		}
	    }

	    /*
	     * If C-A is clockwise from B-A, then the normal
	     * points inwards, so we need to fix it here.
	     * Build a vector from the centroid to vertex A.
	     * If the surface normal points in the same direction,
	     * then the vertices were given in CCW order;
	     * otherwise, vertices were given in CW order, and
	     * the normal needs to be flipped.
	     */
	    VSUB2(work, afp->A, pap->pa_center);
	    f = VDOT(work, afp->peqn);
	    if (f < 0.0) {
		VREVERSE(afp->peqn, afp->peqn);	/* "fix" normal */
		pap->pa_clockwise[pap->pa_faces] = 1;
	    } else {
		pap->pa_clockwise[pap->pa_faces] = 0;
	    }
	    afp->peqn[W] = VDOT(afp->peqn, afp->A);
	    return 0;				/* OK */
	default:
	    /* Merely validate 4th and subsequent points */
	    if (pap->pa_doopt) {
		VSUB2(P_A, point, ofp->arb_UVorig);
		/* Check for new Ulen, Vlen */
		f = VDOT(P_A, ofp->arb_U);
		if (f > ofp->arb_Ulen) {
		    ofp->arb_Ulen = f;
		} else if (f < 0.0) {
		    VJOIN1(ofp->arb_UVorig, ofp->arb_UVorig, f,
			   ofp->arb_U);
		    ofp->arb_Ulen += (-f);
		}
		f = VDOT(P_A, ofp->arb_V);
		if (f > ofp->arb_Vlen) {
		    ofp->arb_Vlen = f;
		} else if (f < 0.0) {
		    VJOIN1(ofp->arb_UVorig, ofp->arb_UVorig, f,
			   ofp->arb_V);
		    ofp->arb_Vlen += (-f);
		}
	    }

	    VSUB2(P_A, point, afp->A);
	    VUNITIZE(P_A);		/* Checking direction only */
	    f = VDOT(afp->peqn, P_A);
	    if (! NEAR_ZERO(f, RT_SLOPPY_DOT_TOL)) {
		/* Non-planar face */
		bu_log("arb(%s): face %s[%d] non-planar, dot=%g\n",
		       name, title, ptno, f);
#ifdef CONSERVATIVE
		return -1;			/* BAD */
#endif
	    }
	    return 0;				/* OK */
    }
    /* NOTREACHED */
}


/**
 * Given an rt_arb_internal structure with 8 points in it, compute the
 * face information.
 *
 * Returns -
 * 0 OK
 * <0 failure
 */
static int
rt_arb_mk_planes(register struct prep_arb *pap, struct rt_arb_internal *aip, const char *name)
{
    vect_t sum;		/* Sum of all endpoints */
    register int i;
    register int j;
    register int k;
    int equiv_pts[8];

    /*
     * Determine a point which is guaranteed to be within the solid.
     * This is done by averaging all the vertices.  This center is
     * needed for rt_arb_add_pnt, which demands a point inside the
     * solid.  The center of the enclosing RPP strategy used for the
     * bounding sphere can be tricked by thin plates which are
     * non-axis aligned, so this dual-strategy is required.  (What a
     * bug hunt!).
     */
    VSETALL(sum, 0);
    for (i = 0; i < 8; i++) {
	VADD2(sum, sum, aip->pt[i]);
    }
    VSCALE(pap->pa_center, sum, 0.125);	/* sum/8 */

    /*
     * Find all points that are equivalent, within the specified tol.
     * Build the array equiv_pts[] so that it is indexed by vertex
     * number, and returns the lowest numbered equivalent vertex (or
     * its own vertex number, if non-equivalent).
     */
    equiv_pts[0] = 0;
    for (i = 1; i < 8; i++) {
	for (j = i-1; j >= 0; j--) {
	    /* Compare vertices I and J */
	    vect_t work;

	    VSUB2(work, aip->pt[i], aip->pt[j]);
	    if (MAGSQ(work) < pap->pa_tol_sq) {
		/* Points I and J are the same, J is lower */
		equiv_pts[i] = equiv_pts[j];
		goto next_point;
	    }
	}
	equiv_pts[i] = i;
    next_point: ;
    }
    if (RT_G_DEBUG & RT_DEBUG_ARB8) {
	bu_log("arb(%s) equiv_pts[] = %d %d %d %d %d %d %d %d\n",
	       name,
	       equiv_pts[0], equiv_pts[1], equiv_pts[2], equiv_pts[3],
	       equiv_pts[4], equiv_pts[5], equiv_pts[6], equiv_pts[7]);
    }

    pap->pa_faces = 0;
    for (i = 0; i < 6; i++) {
	int npts;

	npts = 0;
	for (j = 0; j < 4; j++) {
	    int pt_index;

	    pt_index = rt_arb_info[i].ai_sub[j];
	    if (RT_G_DEBUG & RT_DEBUG_ARB8) {
		bu_log("face %d, j=%d, npts=%d, orig_vert=%d, vert=%d\n",
		       i, j, npts,
		       pt_index, equiv_pts[pt_index]);
	    }
	    pt_index = equiv_pts[pt_index];

	    /* Verify that this point is not the same as an earlier
	     * point, by checking point indices
	     */
	    for (k = npts-1; k >= 0; k--) {
		if (pap->pa_pindex[k][pap->pa_faces] == pt_index) {
		    /* Point is the same -- skip it */
		    goto skip_pt;
		}
	    }
	    if (rt_arb_add_pnt(aip->pt[pt_index],
			      rt_arb_info[i].ai_title, pap, npts, name) == 0) {
		/* Point was accepted */
		pap->pa_pindex[npts][pap->pa_faces] = pt_index;
		npts++;
	    }

	skip_pt:		;
	}

	if (npts < 3) {
	    /* This face is BAD */
	    continue;
	}

	/*
	 * If we ended up with only 3 vertices because the 3rd candidate
	 * was collinear with the first two (making rt_arb_add_pnt return
	 * -1 at ptno==2), the 4th vertex was used for the plane equation
	 * instead and the collinear vertex was silently dropped.  That
	 * leaves the face as a triangle even though all four of the
	 * original ai_sub vertices are coplanar, which breaks edge
	 * connectivity with adjacent faces.
	 *
	 * Recover by finding the dropped vertex, verifying it is still on
	 * the computed face plane, and re-inserting it at its original
	 * position in pa_pindex so that nmg_cmface() creates all four
	 * edges.
	 */
	if (npts == 3) {
	    struct aface *afp = &pap->pa_face[pap->pa_faces];
	    for (j = 0; j < 4; j++) {
		int pt_idx = equiv_pts[rt_arb_info[i].ai_sub[j]];
		int present = 0;
		for (k = 0; k < npts; k++) {
		    if (pap->pa_pindex[k][pap->pa_faces] == pt_idx) {
			present = 1;
			break;
		    }
		}
		if (!present) {
		    /* This vertex was dropped.  Use the same angle-based
		     * coplanarity check as rt_arb_add_pnt's default case:
		     * normalize (P - A) and take its dot product with the
		     * face normal.  If that is near zero the vector is
		     * perpendicular to the normal, i.e. the point is on
		     * the plane.  The magnitude guard avoids passing a
		     * near-zero vector to VUNITIZE; if |P-A| is tiny the
		     * dropped vertex coincides with A which is impossible
		     * here because A is already in the face. */
		    vect_t P_A;
		    fastf_t f;
		    VSUB2(P_A, aip->pt[pt_idx], afp->A);
		    if (MAGNITUDE(P_A) > SMALL_FASTF) {
			VUNITIZE(P_A);
			f = VDOT(afp->peqn, P_A);
			if (NEAR_ZERO(f, RT_SLOPPY_DOT_TOL)) {
			    /* Coplanar: re-insert at position j in
			     * pa_pindex.  pa_pindex has 4 slots (0-3);
			     * npts==3 means slot 3 is free. */
			    for (k = npts; k > j; k--)
				pap->pa_pindex[k][pap->pa_faces] =
				    pap->pa_pindex[k-1][pap->pa_faces];
			    pap->pa_pindex[j][pap->pa_faces] = pt_idx;
			    npts++;
			}
		    }
		    break; /* at most one vertex dropped per face */
		}
	    }
	}

	if (pap->pa_doopt) {
	    register struct oface *ofp;

	    ofp = &pap->pa_opt[pap->pa_faces];
	    /* Scale U and V basis vectors by
	     * the inverse of Ulen and Vlen
	     */
	    ofp->arb_Ulen = 1.0 / ofp->arb_Ulen;
	    ofp->arb_Vlen = 1.0 / ofp->arb_Vlen;
	    VSCALE(ofp->arb_U, ofp->arb_U, ofp->arb_Ulen);
	    VSCALE(ofp->arb_V, ofp->arb_V, ofp->arb_Vlen);
	}

	pap->pa_npts[pap->pa_faces] = npts;
	pap->pa_faces++;
    }
    if (pap->pa_faces < 4  || pap->pa_faces > 6) {
	bu_log("arb(%s):  only %d faces present\n",
	       name, pap->pa_faces);
	return -1;			/* Error */
    }
    return 0;			/* OK */
}


C_DECL void
rt_arb_print(register const struct soltab *stp)
{
    register struct arb_specific *arbp =
	(struct arb_specific *)stp->st_specific;
    register struct aface *afp;
    register int i;

    if (arbp == (struct arb_specific *)0) {
	bu_log("arb(%s):  no faces\n", stp->st_name);
	return;
    }
    bu_log("%d faces:\n", arbp->arb_nmfaces);
    for (i = 0; i < arbp->arb_nmfaces; i++) {
	afp = &(arbp->arb_face[i]);
	VPRINT("A", afp->A);
	HPRINT("Peqn", afp->peqn);
	if (arbp->arb_opt) {
	    register struct oface *op;
	    op = &(arbp->arb_opt[i]);
	    VPRINT("UVorig", op->arb_UVorig);
	    VPRINT("U", op->arb_U);
	    VPRINT("V", op->arb_V);
	    bu_log("Ulen = %g, Vlen = %g\n",
		   op->arb_Ulen, op->arb_Vlen);
	}
    }
}


/**
 * Find the bounding RPP of an arb
 */
C_DECL int
rt_arb_bbox(struct rt_db_internal *ip, point_t *min, point_t *max, const struct bn_tol *UNUSED(tol)) {
    int i;
    struct rt_arb_internal *aip;

    aip = (struct rt_arb_internal *)ip->idb_ptr;
    RT_ARB_CK_MAGIC(aip);

    VSETALL((*min), INFINITY);
    VSETALL((*max), -INFINITY);

    for (i = 0; i < 8; i++) {
	VMINMAX((*min), (*max), aip->pt[i]);
    }

    return 0;
}


static fastf_t
arb_concave_eps(const point_t v[8], const struct bn_tol *tol)
{
    fastf_t minx = v[0][X];
    fastf_t maxx = v[0][X];
    fastf_t miny = v[0][Y];
    fastf_t maxy = v[0][Y];
    fastf_t minz = v[0][Z];
    fastf_t maxz = v[0][Z];

    for (int i = 1; i < 8; ++i) {
	V_MIN(minx, v[i][X]);
	V_MAX(maxx, v[i][X]);
	V_MIN(miny, v[i][Y]);
	V_MAX(maxy, v[i][Y]);
	V_MIN(minz, v[i][Z]);
	V_MAX(maxz, v[i][Z]);
    }
    fastf_t span = maxx - minx;
    if (maxy - miny > span) span = maxy - miny;
    if (maxz - minz > span) span = maxz - minz;

    const struct bn_tol default_tol = BN_TOL_INIT_TOL;
    fastf_t eps = tol ? tol->dist : default_tol.dist; /* distance units */
    fastf_t scale_eps = span * 1.0e-4; /* 1e-4 of span */
    if (scale_eps > eps)
	eps = scale_eps;

    return eps;
}


/**
 * Half‑space test: does point P lie on inner side of quad f?
 */
static bool
point_inside_face(const point_t v[8], const int f[4], const point_t P, const point_t centroid, fastf_t eps)
{
    point_t a, b, n, c, d;

    VSUB2(a, v[f[1]], v[f[0]]);        /* a = v1 - v0 */
    VSUB2(b, v[f[2]], v[f[0]]);        /* b = v2 - v0 */
    VCROSS(n, a, b);                   /* face normal  n = a × b */

    VUNITIZE(n);
    VSUB2(c, centroid, v[f[0]]);       /* c = centroid − v0         */
    if (VDOT(n, c) > 0.0) {            /* make sure n faces OUTward */
        VREVERSE(n, n);
    }

    VSUB2(d, P, v[f[0]]);              /* d = P − v0                */
    return VDOT(n, d) <= eps;          /* inside (or on) the plane? */
}


/**
 * An ARB8 solid is convex iff the line‑segment joining every pair of
 * vertices lies on or inside the solid.
 *
 * To determine this, we 1) get outward facing normals for all 6 faces
 * (outward from the centroid), 2) compute segment midpoint for all 28
 * vertex pairings, and 3) half-space test midpoint against all 6
 * outward facing planes.  If it lies outside any, it's concave.
 */
static bool
arb_is_concave(const struct rt_arb_internal *aip, const struct bn_tol *tol)
{
    register const point_t *v = aip->pt;

    /* to ensure outward facing regardless of vertex ordering */
    point_t centroid = VINIT_ZERO;
    for (size_t i = 0; i < 8; ++i) {
	VADD2(centroid, centroid, v[i]);
    }
    VSCALE(centroid, centroid, 1.0 / 8.0);

    const fastf_t eps = arb_concave_eps(v, tol);

    /* every vertex‑pair midpoint must stay inside */
    for (size_t i = 0; i < 8; ++i) {
	for (size_t j = i + 1; j < 8; ++j) {

	    /* using midpoint as it'll be furthest from plane */
	    point_t mid;
	    VADD2SCALE(mid, v[i], v[j], 0.5); /* (vi + vj)/2 */

	    for (size_t f = 0; f < 6; ++f) {
		if (!point_inside_face(v, rt_arb_info[f].ai_sub, mid, centroid, eps)) {
		    return true; /* concave */
		}
	    }
	}
    }
    return false; /* convex */
}


/**
 * Are all ARB8 faces planar?
 */
static bool
arb_is_planar(const struct rt_arb_internal *aip, const struct bn_tol *tol)
{
    register const point_t *v = aip->pt;

    point_t pts[4] = {VINIT_ZERO, VINIT_ZERO, VINIT_ZERO, VINIT_ZERO};
    static const struct bn_tol default_tol = BN_TOL_INIT_TOL;

    if (!tol)
	tol = &default_tol;

    for (size_t f = 0; f < 6; ++f) {
      VMOVE(pts[0], v[rt_arb_info[f].ai_sub[0]]);
      VMOVE(pts[1], v[rt_arb_info[f].ai_sub[1]]);
      VMOVE(pts[2], v[rt_arb_info[f].ai_sub[2]]);
      VMOVE(pts[3], v[rt_arb_info[f].ai_sub[3]]);
      if (!bg_coplanar_pts((const point_t *)pts, 4, tol)) {
        return false;
      }
    }
    return true; /* all coplanar */
}


static int
arb_face_label(struct bu_vls *label, const int face[4])
{
    bu_vls_trunc(label, 0);
    for (int i = 0; i < 4; i++) {
	if (face[i] < 0)
	    continue;
	bu_vls_printf(label, "%d", face[i] + 1);
    }
    return bu_vls_strlen(label) ? 0 : -1;
}


static int
arb_face_plane(plane_t plane, const point_t v[8], const int face[4], const struct bn_tol *tol)
{
    int uniq[4];
    int nuniq = 0;

    for (int i = 0; i < 4; i++) {
	int dup = 0;

	if (face[i] < 0)
	    continue;

	for (int j = 0; j < nuniq; j++) {
	    if (VNEAR_EQUAL(v[face[i]], v[uniq[j]], tol->dist)) {
		dup = 1;
		break;
	    }
	}

	if (!dup)
	    uniq[nuniq++] = face[i];
    }

    if (nuniq < 3)
	return -1;

    for (int i = 0; i < nuniq - 2; i++) {
	for (int j = i + 1; j < nuniq - 1; j++) {
	    for (int k = j + 1; k < nuniq; k++) {
		if (bg_make_plane_3pnts(plane, v[uniq[i]], v[uniq[j]], v[uniq[k]], tol) == 0)
		    return 0;
	    }
	}
    }

    return -1;
}


static int
arb_face_is_coplanar(const point_t v[8], const int face[4], const struct bn_tol *tol)
{
    point_t pts[4] = {VINIT_ZERO, VINIT_ZERO, VINIT_ZERO, VINIT_ZERO};
    int npts = 0;

    for (int i = 0; i < 4; i++) {
	if (face[i] < 0)
	    continue;
	VMOVE(pts[npts], v[face[i]]);
	npts++;
    }

    return bg_coplanar_pts((const point_t *)pts, npts, tol);
}


static int
arb_face_unique(int uniq[4], const point_t v[8], const int face[4], const struct bn_tol *tol)
{
    int nuniq = 0;

    for (int i = 0; i < 4; i++) {
	int dup = 0;

	if (face[i] < 0)
	    continue;

	for (int j = 0; j < nuniq; j++) {
	    if (VNEAR_EQUAL(v[face[i]], v[uniq[j]], tol->dist)) {
		dup = 1;
		break;
	    }
	}

	if (!dup)
	    uniq[nuniq++] = face[i];
    }

    return nuniq;
}


static int
arb_faces_share_edge(const int *f1, int n1, const int *f2, int n2)
{
    int shared = 0;

    for (int i = 0; i < n1; i++) {
	for (int j = 0; j < n2; j++) {
	    if (f1[i] == f2[j])
		shared++;
	}
    }

    return shared >= 2;
}


static int
arb_tri_uses_shared_vertex(const int t1[3], const int t2[3])
{
    for (int i = 0; i < 3; i++) {
	for (int j = 0; j < 3; j++) {
	    if (t1[i] == t2[j])
		return 1;
	}
    }

    return 0;
}


static int
arb_tris_have_same_winding(const point_t v[8], int a0, int a1, int a2,
			   int b0, int b1, int b2)
{
    vect_t a_first, a_second, a_normal;
    vect_t b_first, b_second, b_normal;

    VSUB2(a_first, v[a1], v[a0]);
    VSUB2(a_second, v[a2], v[a0]);
    VCROSS(a_normal, a_first, a_second);
    VSUB2(b_first, v[b1], v[b0]);
    VSUB2(b_second, v[b2], v[b0]);
    VCROSS(b_normal, b_first, b_second);

    return VDOT(a_normal, b_normal) > 0.0;
}


static int
arb_add_face_tris(int tris[12][3], int tcnt, const point_t v[8],
		  const int face[4], int nface)
{
    if (nface == 3) {
	tris[tcnt][0] = face[0];
	tris[tcnt][1] = face[1];
	tris[tcnt][2] = face[2];
	return tcnt + 1;
    }
    /* A fan about face[0] is not a valid triangulation when face[3] is
     * reflex.  Use the diagonal whose two triangles have consistent
     * winding.  A simple planar quadrilateral always has at least one such
     * diagonal; self-intersecting cycles are rejected before this helper is
     * called. */
    if (arb_tris_have_same_winding(v, face[0], face[1], face[2],
	    face[0], face[2], face[3])) {
	tris[tcnt][0] = face[0];
	tris[tcnt][1] = face[1];
	tris[tcnt][2] = face[2];
	tcnt++;

	tris[tcnt][0] = face[0];
	tris[tcnt][1] = face[2];
	tris[tcnt][2] = face[3];
	return tcnt + 1;
    }

    if (!arb_tris_have_same_winding(v, face[0], face[1], face[3],
	    face[1], face[2], face[3]))
	return -1;

    tris[tcnt][0] = face[0];
    tris[tcnt][1] = face[1];
    tris[tcnt][2] = face[3];
    tcnt++;

    tris[tcnt][0] = face[1];
    tris[tcnt][1] = face[2];
    tris[tcnt][2] = face[3];
    return tcnt + 1;
}


static int
arb_face_cycle_is_twisted(const point_t v[8], const int face[4], const struct bn_tol *tol)
{
    int uniq[4];
    int nuniq = arb_face_unique(uniq, v, face, tol);

    vect_t first_dir;
    vect_t second_dir;
    fastf_t distances[2];

    if (nuniq < 4)
	return 0;

    /* Concavity says nothing about whether the boundary cycle crosses
     * itself.  Test the two pairs of non-adjacent boundary edges directly;
     * the previous triangle-overlap test mislabeled a valid reflex quad
     * whenever only its second diagonal was interior. */
    VSUB2(first_dir, v[uniq[1]], v[uniq[0]]);
    VSUB2(second_dir, v[uniq[3]], v[uniq[2]]);
    if (bg_isect_lseg3_lseg3(distances, v[uniq[0]], first_dir,
	    v[uniq[2]], second_dir, tol) >= 0)
	return 1;

    VSUB2(first_dir, v[uniq[2]], v[uniq[1]]);
    VSUB2(second_dir, v[uniq[0]], v[uniq[3]]);
    return bg_isect_lseg3_lseg3(distances, v[uniq[1]], first_dir,
	v[uniq[3]], second_dir, tol) >= 0;
}


static int
arb_is_twisted(const struct rt_arb_internal *arb, int cgtype, const struct bn_tol *tol)
{
    const int arb_faces[5][24] = rt_arb_faces;
    const point_t *v = arb->pt;
    int face_verts[6][4];
    int face_vert_cnt[6];
    int tris[12][3];
    int tri_faces[12];
    int tcnt = 0;
    int nfaces = 0;
    int type = cgtype - ARB4;

    for (int i = 0; i < 6; i++) {
	const int *face = &arb_faces[type][i*4];
	plane_t plane;
	int ntcnt;

	if (face[0] == -1)
	    break;
	if (arb_face_plane(plane, v, face, tol) < 0)
	    return 1;

	face_vert_cnt[nfaces] = arb_face_unique(face_verts[nfaces], v, face, tol);
	if (face_vert_cnt[nfaces] < 3)
	    return 1;
	if (arb_face_cycle_is_twisted(v, face, tol))
	    return 1;

	ntcnt = arb_add_face_tris(tris, tcnt, v, face_verts[nfaces],
	    face_vert_cnt[nfaces]);
	if (ntcnt < 0)
	    return 1;
	for (int t = tcnt; t < ntcnt; t++)
	    tri_faces[t] = nfaces;
	tcnt = ntcnt;
	nfaces++;
    }

    for (int i = 0; i < tcnt; i++) {
	for (int j = i + 1; j < tcnt; j++) {
	    int fi = tri_faces[i];
	    int fj = tri_faces[j];

	    if (fi == fj)
		continue;
	    if (arb_faces_share_edge(face_verts[fi], face_vert_cnt[fi], face_verts[fj], face_vert_cnt[fj]))
		continue;
	    if (arb_tri_uses_shared_vertex(tris[i], tris[j]))
		continue;
	    if (bg_tri_tri_isect((fastf_t *)v[tris[i][0]], (fastf_t *)v[tris[i][1]], (fastf_t *)v[tris[i][2]],
				 (fastf_t *)v[tris[j][0]], (fastf_t *)v[tris[j][1]], (fastf_t *)v[tris[j][2]])) {
		return 1;
	    }
	}
    }

    return 0;
}


int
rt_arb_functab_validate(struct bu_vls *error_msg, const struct rt_db_internal *ip, const struct bn_tol *tol)
{
    struct rt_arb_internal *arb;
    int issues = 0;
    struct bu_vls arb_log = BU_VLS_INIT_ZERO;

    RT_CK_DB_INTERNAL(ip);
    arb = (struct rt_arb_internal *)ip->idb_ptr;
    RT_ARB_CK_MAGIC(arb);

    if (rt_arb_validate(&arb_log, arb, tol, &issues) == 0) {
        bu_vls_free(&arb_log);
        return 0; // valid
    }

    const char *comma = "";
    bu_vls_printf(error_msg, "[");
    if (issues & RT_ARB_VALIDATE_NONSTANDARD) {
        bu_vls_printf(error_msg, "%s{\"problem_type\":\"non_standard_ordering\"}", comma);
        comma = ",";
    }
    if (issues & RT_ARB_VALIDATE_NONCOPLANAR) {
        bu_vls_printf(error_msg, "%s{\"problem_type\":\"non_coplanar_face\"}", comma);
        comma = ",";
    }
    if (issues & RT_ARB_VALIDATE_CONCAVE) {
        bu_vls_printf(error_msg, "%s{\"problem_type\":\"concave\"}", comma);
        comma = ",";
    }
    if (issues & RT_ARB_VALIDATE_TWISTED) {
        bu_vls_printf(error_msg, "%s{\"problem_type\":\"twisted\"}", comma);
        comma = ",";
    }
    if (issues & RT_ARB_VALIDATE_NONFINITE) {
        bu_vls_printf(error_msg, "%s{%cproblem_type%c:%cnon_finite_coordinate%c}",
                      comma, '"', '"', '"', '"');
    }
    bu_vls_printf(error_msg, "]");

    bu_vls_free(&arb_log);
    return issues;
}

int
rt_arb_validate(struct bu_vls *error_msg_ret, const struct rt_arb_internal *arb, const struct bn_tol *tol, int *issues)
{
    const int arb_faces[5][24] = rt_arb_faces;
    int ret = 0;
    int nonplanar_faces[6] = {0, 0, 0, 0, 0, 0};
    static const struct bn_tol default_tol = BN_TOL_INIT_TOL;
    struct rt_arb_internal arb_copy;
    int uvec[8], svec[11];
    int cgtype = 0;
    int type = 0;

    RT_ARB_CK_MAGIC(arb);

    if (!tol)
	tol = &default_tol;
    BN_CK_TOL(tol);

    for (int vertex = 0; vertex < 8; vertex++) {
	for (int axis = 0; axis < 3; axis++) {
	    if (!isfinite(arb->pt[vertex][axis])) {
		ret |= RT_ARB_VALIDATE_NONFINITE;
		if (error_msg_ret)
		    bu_vls_printf(error_msg_ret, "vertex %d has a non-finite %c coordinate\n",
				  vertex + 1, "XYZ"[axis]);
	    }
	}
    }
    if (ret) {
	if (issues)
	    *issues = ret;
	return ret;
    }

    memcpy(&arb_copy, arb, sizeof(struct rt_arb_internal));
    if (rt_arb_get_cgtype(&cgtype, &arb_copy, tol, uvec, svec) == 0) {
	ret |= RT_ARB_VALIDATE_TWISTED;
	if (error_msg_ret)
	    bu_vls_printf(error_msg_ret, "invalid ARB vertex equivalence pattern\n");
	if (issues)
	    *issues = ret;
	return ret;
    }
    type = cgtype - ARB4;

    if (rt_arb_nonstandard_encoding(arb, tol->dist_sq)) {
	ret |= RT_ARB_VALIDATE_NONSTANDARD;
	if (error_msg_ret)
	    bu_vls_printf(error_msg_ret, "non-standard vertex ordering/encoding\n");
	if (issues)
	    *issues = ret;
	return ret;
    }

    for (int f = 0; f < 6; f++) {
	const int *face = &arb_faces[type][f*4];

	if (face[0] == -1)
	    break;
	if (!arb_face_is_coplanar(arb->pt, face, tol)) {
	    ret |= RT_ARB_VALIDATE_NONCOPLANAR;
	    nonplanar_faces[f] = 1;
	}
    }

    if (ret & RT_ARB_VALIDATE_NONCOPLANAR) {
	if (error_msg_ret) {
	    int first = 1;
	    bu_vls_printf(error_msg_ret, "non-coplanar face(s):");
	    for (int f = 0; f < 6; f++) {
		const int *face = &arb_faces[type][f*4];
		struct bu_vls label = BU_VLS_INIT_ZERO;

		if (face[0] == -1)
		    break;
		if (!nonplanar_faces[f])
		    continue;
		if (arb_face_label(&label, face) == 0)
		    bu_vls_printf(error_msg_ret, "%s %s", first ? "" : ",", bu_vls_cstr(&label));
		bu_vls_free(&label);
		first = 0;
	    }
	    bu_vls_printf(error_msg_ret, "\n");
	}
    }

    if (!(ret & RT_ARB_VALIDATE_NONCOPLANAR) && cgtype == ARB8 && arb_is_concave(arb, tol)) {
	ret |= RT_ARB_VALIDATE_CONCAVE;
	if (error_msg_ret)
	    bu_vls_printf(error_msg_ret, "concave ARB volume\n");
    }

    if (arb_is_twisted(arb, cgtype, tol)) {
	ret |= RT_ARB_VALIDATE_TWISTED;
	if (error_msg_ret)
	    bu_vls_printf(error_msg_ret, "twisted/self-intersecting ARB face definition\n");
    }

    if (issues)
	*issues = ret;

    return ret;
}


/* helper: is triangle (p,q,r) oriented the same as face normal N ? */
static bool
tri_matches_face(const point_t p, const point_t q, const point_t r, const vect_t  N)
{
    vect_t u, v, tN;
    VSUB2(u, q, p);
    VSUB2(v, r, p);
    VCROSS(tN, u, v);
    return VDOT(tN, N) > 0.0;   /* same hemi‑space ⇒ correct winding */
}


/**
 * Note: Current implementation to BOT assumes ARBs are planar.
 * Possible to expand support for non-planar via BREP or subdivision..
 */
static struct rt_bot_internal *
arb_to_bot(const struct rt_arb_internal *aip, const struct arb_specific *asp)
{
    size_t i;
    struct rt_bot_internal *bot;

    RT_ARB_CK_MAGIC(aip);

    BU_ALLOC(bot, struct rt_bot_internal);
    bot->magic = RT_BOT_INTERNAL_MAGIC;
    bot->mode = RT_BOT_SOLID;
    bot->orientation = RT_BOT_UNORIENTED;
    bot->bot_flags = 0;

    static const int face_v[6][4] = {
	{3,2,1,0}, {4,5,6,7}, {4,7,3,0},
	{2,6,5,1}, {1,5,4,0}, {7,6,2,3}
    };
    bot->num_faces = asp->arb_nmfaces * 2;
    bot->faces = (int *)bu_calloc(bot->num_faces*3, sizeof(int), "bot->faces");

    bot->num_vertices = 8;
    bot->vertices = (fastf_t *)bu_calloc(bot->num_vertices*3, sizeof(fastf_t), "bot->vertices");
    for (i=0; i < bot->num_vertices; i++) {
	VMOVE(&bot->vertices[3*i], aip->pt[i]);
    }

    size_t f = 0; /* track the face we're adding */
    for (int q = 0; q < asp->arb_nmfaces; ++q) {
	const struct aface *afp = &(asp->arb_face[q]);

	/* test so all triangles wind same as face */
	int a = face_v[q][0];
	int b = face_v[q][1];
	int c = face_v[q][2];
	int d = face_v[q][3];

	int triA1[3] = {a, b, c};
	int triA2[3] = {a, c, d}; /* <= if diagonal a‑c */
	int triB1[3] = {a, b, d};
	int triB2[3] = {b, c, d}; /* <= if diagonal b‑d */

	bool good_ac =
	    tri_matches_face(aip->pt[a], aip->pt[b], aip->pt[c], afp->peqn)
	    && tri_matches_face(aip->pt[a], aip->pt[c], aip->pt[d], afp->peqn);

	/* indices for our two face triangles */
	int *tri1 = good_ac ? triA1 : triB1;
	int *tri2 = good_ac ? triA2 : triB2;

	vect_t ab, ac, n;
	VSUB2(ab, aip->pt[b], aip->pt[a]);
	VSUB2(ac, aip->pt[c], aip->pt[a]);
	VCROSS(n, ab, ac);
	if (VDOT(n, afp->peqn) < 0.0) {
	    /* wrong winding – swap */
	    int tmp = tri1[1];
	    tri1[1] = tri1[2];
	    tri1[2] = tmp;
	    tmp = tri2[1];
	    tri2[1] = tri2[2];
	    tri2[2] = tmp;
	}

	memcpy(&bot->faces[3*f++], tri1, 3*sizeof(int));
	memcpy(&bot->faces[3*f++], tri2, 3*sizeof(int));
    }

    bot->thickness = NULL;
    bot->face_mode = NULL;
    bot->normals = NULL;
    bot->num_normals = 0;
    bot->face_normals = NULL;
    bot->num_face_normals = 0;
    bot->uvs = NULL;
    bot->num_uvs = 0;
    bot->face_uvs = NULL;
    bot->num_face_uvs = 0;

    return bot;
}


/**
 * This is packaged as a separate function, so that it can also be
 * called "on the fly" from the UV mapper.
 *
 * Returns -
 * 0 OK
 * !0 failure
 */
static int
rt_arb_setup(struct soltab *stp, struct rt_arb_internal *aip, struct rt_i *rtip, int uv_wanted)
{
    register int i;
    struct prep_arb pa;
    struct arb_specific *arbp = NULL;;

    RT_ARB_CK_MAGIC(aip);

    pa.pa_doopt = uv_wanted;
    if (rtip) {
	pa.pa_tol_sq = rtip->rti_tol.dist_sq;
    } else {
	struct bn_tol defaults = BN_TOL_INIT_TOL;
	rt_tol_default(&defaults);
	pa.pa_tol_sq = defaults.dist_sq;
    }

    if (rt_arb_mk_planes(&pa, aip, "(prep)") < 0) {
	return -2;		/* Error */
    }

    /*
     * Allocate a private copy of the accumulated parameters
     * of exactly the right size.
     * The size to malloc is chosen based upon the
     * exact number of faces.
     */
    {
	if ((arbp = (struct arb_specific *)stp->st_specific) == 0) {
	    arbp = (struct arb_specific *)bu_malloc(
		sizeof(struct arb_specific) +
		sizeof(struct aface) * (pa.pa_faces - 4),
		"arb_specific");
	    stp->st_specific = (void *)arbp;
	}
	arbp->arb_nmfaces = pa.pa_faces;
	memcpy((char *)arbp->arb_face, (char *)pa.pa_face,
	       pa.pa_faces * sizeof(struct aface));

	if (uv_wanted) {
	    register struct oface *ofp;

	    /*
	     * To avoid a multi-processor race here,
	     * copy the data first, THEN update arb_opt,
	     * because arb_opt doubles as the "UV avail" flag.
	     */
	    ofp = (struct oface *)bu_malloc(
		pa.pa_faces * sizeof(struct oface), "arb_opt");
	    memcpy((char *)ofp, (char *)pa.pa_opt,
		   pa.pa_faces * sizeof(struct oface));
	    arbp->arb_opt = ofp;
	} else {
	    arbp->arb_opt = NULL;
	}
    }

    if (pa.pa_faces == 6 && arb_is_concave(aip, rtip ? &rtip->rti_tol : NULL)) {
	if (UNLIKELY(RT_G_DEBUG & RT_DEBUG_ARB8)) {
	    bu_log("ARB8(%s) IS CONCAVE\n", stp->st_dp?stp->st_name:"_unnamed_");
	    rt_arb_print(stp);
	}

	/* get a bot for this arb, then pretend */
	struct rt_bot_internal *botp = arb_to_bot(aip, arbp);
	rt_obj_free(stp);

	stp->st_id = ID_BOT;
	stp->st_meth = &OBJ[ID_BOT];
	stp->st_specific = NULL; /* reset for BoT prep */

	struct rt_db_internal internal;
	RT_DB_INTERNAL_INIT(&internal);
	internal.idb_major_type = DB5_MAJORTYPE_BRLCAD;
	internal.idb_type = ID_BOT;
	internal.idb_meth = &OBJ[ID_BOT];
	internal.idb_ptr = botp;

	int status = rt_obj_prep(stp, &internal, rtip);
	rt_db_free_internal(&internal);
	return status;
    }
    if (UNLIKELY(RT_G_DEBUG & RT_DEBUG_ARB8)) {
	if (pa.pa_faces == 6 && !arb_is_planar(aip, NULL)) {
	    bu_log("ARB8(%s) IS NON-PLANAR\n", stp->st_dp?stp->st_name:"_unnamed_");
	}
    }

    /*
     * Compute bounding sphere which contains the bounding RPP.
     * Find min and max of the point coordinates to find the
     * bounding RPP.  Note that this center is NOT guaranteed
     * to be contained within the solid!
     */
    {
	vect_t work;
	register fastf_t f;

	for (i = 0; i < 8; i++) {
	    VMINMAX(stp->st_min, stp->st_max, aip->pt[i]);
	}
	VADD2SCALE(stp->st_center, stp->st_min, stp->st_max, 0.5);
	VSUB2SCALE(work, stp->st_max, stp->st_min, 0.5);

	f = work[X];
	if (work[Y] > f) f = work[Y];
	if (work[Z] > f) f = work[Z];
	stp->st_aradius = f;
	stp->st_bradius = MAGNITUDE(work);
    }

    return 0;		/* OK */
}


/**
 * This is the actual LIBRT "prep" interface.
 *
 * Returns -
 * 0 OK
 * !0 failure
 */
C_DECL int
rt_arb_prep(struct soltab *stp, struct rt_db_internal *ip, struct rt_i *rtip)
{
    struct rt_arb_internal *aip;

    RT_CK_DB_INTERNAL(ip);
    aip = (struct rt_arb_internal *)ip->idb_ptr;
    RT_ARB_CK_MAGIC(aip);

    return rt_arb_setup(stp, aip, rtip, 0);
}


/**
 * Function -
 * Shoot a ray at an ARB8.
 *
 * Algorithm -
 * The intersection distance is computed for each face.  The largest
 * IN distance and the smallest OUT distance are used as the entry and
 * exit points.
 *
 * Returns -
 * 0 MISS
 * >0 HIT
 */
C_DECL int
rt_arb_shot(struct soltab *stp, register struct xray *rp, struct application *ap, struct seg *seghead)
{
    struct arb_specific *arbp = (struct arb_specific *)stp->st_specific;
    int iplane, oplane;
    fastf_t in, out;	/* ray in/out distances */
    register struct aface *afp;
    register int j;

    in = -INFINITY;
    out = INFINITY;
    iplane = oplane = -1;

    if (RT_G_DEBUG & RT_DEBUG_ARB8) {
	bu_log("\n\n------------\n arb: ray point %g %g %g -> %g %g %g\n",
	       V3ARGS(rp->r_pt),
	       V3ARGS(rp->r_dir));
    }

    /* consider each face */
    for (afp = &arbp->arb_face[j=arbp->arb_nmfaces-1]; j >= 0; j--, afp--) {
	fastf_t dn;		/* Direction dot Normal */
	fastf_t dxbdn;
	fastf_t s;

	/* XXX some of this math should be prep work
	 * (including computing dxbdn/dn ?) *$*/
	dxbdn = VDOT(afp->peqn, rp->r_pt) - afp->peqn[W];
	dn = -VDOT(afp->peqn, rp->r_dir);

	if (RT_G_DEBUG & RT_DEBUG_ARB8) {
	    HPRINT("arb: Plane Equation", afp->peqn);
	    bu_log("arb: dn=%g dxbdn=%g s=%g\n", dn, dxbdn, dxbdn/dn);
	}

	if (dn < -SQRT_SMALL_FASTF) {
	    /* exit point, when dir.N < 0.  out = min(out, s) */
	    if (out > (s = dxbdn/dn)) {
		out = s;
		oplane = j;
	    }
	} else if (dn > SQRT_SMALL_FASTF) {
	    /* entry point, when dir.N > 0.  in = max(in, s) */
	    if (in < (s = dxbdn/dn)) {
		in = s;
		iplane = j;
	    }
	} else {
	    /* ray is parallel to plane when dir.N == 0.
	     * If it is outside the solid, stop now.
	     * Allow very small amount of slop, to catch
	     * rays that lie very nearly in the plane of a face.
	     */
	    if (dxbdn > SQRT_SMALL_FASTF)
		return 0;	/* MISS */
	}
	if (in > out)
	    return 0;	/* MISS */
    }
    /* Validate */
    if (iplane == -1 || oplane == -1) {
	const char *name = NULL;
	if (stp->st_dp && stp->st_name)
	    name = stp->st_name;
	else
	    name = "_unnamed_";
	bu_log("rt_arb_shoot(%s): 1 hit => MISS\n", name);
	return 0;	/* MISS */
    }
    if (in >= out || out >= INFINITY)
	return 0;	/* MISS */

    if (seghead) {
	register struct seg *segp;

	RT_GET_SEG(segp, ap->a_resource);
	segp->seg_stp = stp;
	segp->seg_in.hit_dist = in;
	segp->seg_in.hit_surfno = iplane;

	segp->seg_out.hit_dist = out;
	segp->seg_out.hit_surfno = oplane;
	BU_LIST_INSERT(&(seghead->l), &(segp->l));
    }
    return 2;			/* HIT */
}


#define RT_ARB8_SEG_MISS(SEG)	(SEG).seg_stp=RT_SOLTAB_NULL
/**
 * This is the Becker vector version
 */
C_DECL void
rt_arb_vshot(struct soltab **stp, struct xray **rp, struct seg *segp, int n, struct application *ap)
/* An array of solid pointers */
/* An array of ray pointers */
/* array of segs (results returned) */
/* Number of ray/object pairs */

{
    register int j, i;
    register struct arb_specific *arbp;
    fastf_t dn;		/* Direction dot Normal */
    fastf_t dxbdn;
    fastf_t s;

    if (ap) RT_CK_APPLICATION(ap);

    /* Initialize return values */
    for (i = 0; i < n; i++) {
	segp[i].seg_stp = stp[i];	/* Assume hit, if 0 then miss */
	segp[i].seg_in.hit_dist = -INFINITY;    /* used as in */
	segp[i].seg_in.hit_surfno = -1;		/* used as iplane */
	segp[i].seg_out.hit_dist = INFINITY;    /* used as out */
	segp[i].seg_out.hit_surfno = -1;	/* used as oplane */
/* segp[i].seg_next = SEG_NULL;*/
    }

    /* consider each face */
    for (j = 0; j < 6; j++) {
	/* for each ray/arb_face pair */
	for (i = 0; i < n; i++) {
	    if (stp[i] == 0) continue;	/* skip this ray */
	    if (segp[i].seg_stp == 0) continue;	/* miss */

	    arbp= (struct arb_specific *) stp[i]->st_specific;
	    if (arbp->arb_nmfaces <= j)
		continue; /* faces of this ARB are done */

	    dxbdn = VDOT(arbp->arb_face[j].peqn, rp[i]->r_pt) -
		arbp->arb_face[j].peqn[W];
	    if ((dn = -VDOT(arbp->arb_face[j].peqn, rp[i]->r_dir)) < -SQRT_SMALL_FASTF) {
		/* exit point, when dir.N < 0.  out = min(out, s) */
		if (segp[i].seg_out.hit_dist > (s = dxbdn/dn)) {
		    segp[i].seg_out.hit_dist = s;
		    segp[i].seg_out.hit_surfno = j;
		}
	    } else if (dn > SQRT_SMALL_FASTF) {
		/* entry point, when dir.N > 0.  in = max(in, s) */
		if (segp[i].seg_in.hit_dist < (s = dxbdn/dn)) {
		    segp[i].seg_in.hit_dist = s;
		    segp[i].seg_in.hit_surfno = j;
		}
	    } else {
		/* ray is parallel to plane when dir.N == 0.
		 * If it is outside the solid, stop now */
		if (dxbdn > SQRT_SMALL_FASTF) {
		    RT_ARB8_SEG_MISS(segp[i]);		/* MISS */
		}
	    }
	    if (segp[i].seg_in.hit_dist > segp[i].seg_out.hit_dist) {
		RT_ARB8_SEG_MISS(segp[i]);		/* MISS */
	    }
	} /* for each ray/arb_face pair */
    } /* for each arb_face */

    /*
     * Validate for each ray/arb_face pair
     * Segment was initialized as "good" (seg_stp set valid);
     * that is revoked here on misses.
     */
    for (i = 0; i < n; i++) {
	if (stp[i] == 0) continue;		/* skip this ray */
	if (segp[i].seg_stp == 0) continue;	/* missed */

	if (segp[i].seg_in.hit_surfno == -1 ||
	    segp[i].seg_out.hit_surfno == -1) {
	    RT_ARB8_SEG_MISS(segp[i]);		/* MISS */
	} else if (segp[i].seg_in.hit_dist >= segp[i].seg_out.hit_dist ||
		   segp[i].seg_out.hit_dist >= INFINITY) {
	    RT_ARB8_SEG_MISS(segp[i]);		/* MISS */
	}
    }
}


/**
 * Given ONE ray distance, return the normal and entry/exit point.
 */
C_DECL void
rt_arb_norm(register struct hit *hitp, struct soltab *stp, register struct xray *rp)
{
    register struct arb_specific *arbp =
	(struct arb_specific *)stp->st_specific;
    register int h;

    VJOIN1(hitp->hit_point, rp->r_pt, hitp->hit_dist, rp->r_dir);
    h = hitp->hit_surfno;
    VMOVE(hitp->hit_normal, arbp->arb_face[h].peqn);
}


/**
 * Return the "curvature" of the ARB face.  Pick a principle direction
 * orthogonal to normal, and indicate no curvature.
 */
C_DECL void
rt_arb_curve(register struct curvature *cvp, register struct hit *hitp, struct soltab *stp)
{
    if (stp) RT_CK_SOLTAB(stp);

    bn_vec_ortho(cvp->crv_pdir, hitp->hit_normal);
    cvp->crv_c1 = cvp->crv_c2 = 0;
}


/**
 * For a hit on a face of an ARB, return the (u, v) coordinates of the
 * hit point.  0 <= u, v <= 1.
 *
 * u extends along the arb_U direction defined by B-A,
 * v extends along the arb_V direction defined by Nx(B-A).
 */
C_DECL void
rt_arb_uv(struct application *ap, struct soltab *stp, register struct hit *hitp, register struct uvcoord *uvp)
{
    register struct arb_specific *arbp =
	(struct arb_specific *)stp->st_specific;
    struct oface *ofp;
    vect_t P_A;
    fastf_t r;
    vect_t rev_dir;
    fastf_t dot_N;
    vect_t UV_dir;
    fastf_t *norm;
    fastf_t min_r_U, min_r_V;

    if (arbp->arb_opt == (struct oface *)0) {
	register int ret = 0;
	struct rt_db_internal intern;
	struct rt_arb_internal *aip;

	if (rt_db_get_internal(&intern, stp->st_dp, ap->a_rt_i->rti_dbip, stp->st_matp) < 0) {
	    bu_log("rt_arb_uv(%s) rt_db_get_internal failure\n",
		   stp->st_name);
	    return;
	}
	RT_CK_DB_INTERNAL(&intern);
	aip = (struct rt_arb_internal *)intern.idb_ptr;
	RT_ARB_CK_MAGIC(aip);

	/*
	 * The double check of arb_opt is to avoid the case where
	 * another processor did the UV setup while this processor was
	 * waiting in bu_semaphore_acquire().
	 */
	bu_semaphore_acquire(RT_SEM_MODEL);
	if (arbp->arb_opt == (struct oface *)0) {
	    ret = rt_arb_setup(stp, aip, ap->a_rt_i, 1);
	}
	bu_semaphore_release(RT_SEM_MODEL);

	rt_db_free_internal(&intern);

	if (ret != 0 || arbp->arb_opt == (struct oface *)0) {
	    bu_log("rt_arb_uv(%s) dynamic setup failure st_specific=%p, optp=%p\n",
		   stp->st_name,
		   stp->st_specific, (void *)arbp->arb_opt);
	    return;
	}
	if (RT_G_DEBUG&RT_DEBUG_SOLIDS)
	    rt_pr_soltab(stp);
    }

    ofp = &arbp->arb_opt[hitp->hit_surfno];

    VSUB2(P_A, hitp->hit_point, ofp->arb_UVorig);
    /* Flipping v is an artifact of how the faces are built */
    uvp->uv_u = VDOT(P_A, ofp->arb_U);
    uvp->uv_v = 1.0 - VDOT(P_A, ofp->arb_V);
    if (uvp->uv_u < 0 || uvp->uv_v < 0 || uvp->uv_u > 1 || uvp->uv_v > 1) {
	bu_log("arb_uv: bad uv=%g, %g\n", uvp->uv_u, uvp->uv_v);
	/* Fix it up */
	if (uvp->uv_u < 0) uvp->uv_u = (-uvp->uv_u);
	if (uvp->uv_v < 0) uvp->uv_v = (-uvp->uv_v);
    }
    r = ap->a_rbeam + ap->a_diverge * hitp->hit_dist;
    min_r_U = r * ofp->arb_Ulen;
    min_r_V = r * ofp->arb_Vlen;
    VREVERSE(rev_dir, ap->a_ray.r_dir);
    norm = &arbp->arb_face[hitp->hit_surfno].peqn[0];
    dot_N = VDOT(rev_dir, norm);
    VJOIN1(UV_dir, rev_dir, -dot_N, norm);
    VUNITIZE(UV_dir);
    uvp->uv_du = r * VDOT(UV_dir, ofp->arb_U) / dot_N;
    uvp->uv_dv = r * VDOT(UV_dir, ofp->arb_V) / dot_N;
    if (uvp->uv_du < 0.0)
	uvp->uv_du = -uvp->uv_du;
    if (uvp->uv_du < min_r_U)
	uvp->uv_du = min_r_U;
    if (uvp->uv_dv < 0.0)
	uvp->uv_dv = -uvp->uv_dv;
    if (uvp->uv_dv < min_r_V)
	uvp->uv_dv = min_r_V;
}


C_DECL void
rt_arb_free(register struct soltab *stp)
{
    register struct arb_specific *arbp =
	(struct arb_specific *)stp->st_specific;

    if (arbp->arb_opt)
	bu_free((void *)arbp->arb_opt, "arb_opt");
    bu_free((char *)arbp, "arb_specific");
}


#define ARB_FACE(vlist_vlfree, vlist_head, arb_pts, a, b, c, d) \
    BV_ADD_VLIST(vlist_vlfree, vlist_head, arb_pts[a], BV_VLIST_LINE_MOVE); \
    BV_ADD_VLIST(vlist_vlfree, vlist_head, arb_pts[b], BV_VLIST_LINE_DRAW); \
    BV_ADD_VLIST(vlist_vlfree, vlist_head, arb_pts[c], BV_VLIST_LINE_DRAW); \
    BV_ADD_VLIST(vlist_vlfree, vlist_head, arb_pts[d], BV_VLIST_LINE_DRAW);

/**
 * Plot an ARB by tracing out four "U" shaped contours This draws each
 * edge only once.
 *
 * TODO: does not currently optimize for arb7/6/5/4, but should.
 */
C_DECL int
rt_arb_plot(struct bu_list *vhead, struct rt_db_internal *ip, const struct bg_tess_tol *UNUSED(ttol), const struct bn_tol *UNUSED(tol), const struct bview *UNUSED(info))
{
    point_t *pts;
    struct rt_arb_internal *aip;
    struct bu_list *vlfree = &rt_vlfree;

    BU_CK_LIST_HEAD(vhead);
    RT_CK_DB_INTERNAL(ip);
    aip = (struct rt_arb_internal *)ip->idb_ptr;
    RT_ARB_CK_MAGIC(aip);

    /* FIXME: blindly adds to vlist even when edge is collapsed */
    pts = aip->pt;
    ARB_FACE(vlfree, vhead, pts, 0, 1, 2, 3);
    ARB_FACE(vlfree, vhead, pts, 4, 0, 3, 7);
    ARB_FACE(vlfree, vhead, pts, 5, 4, 7, 6);
    ARB_FACE(vlfree, vhead, pts, 1, 5, 6, 2);

    return 0;
}

C_DECL int
rt_arb_class(const struct soltab *stp, const vect_t min, const vect_t max, const struct bn_tol *tol)
{
    register struct arb_specific *arbp = (struct arb_specific *)stp->st_specific;
    register int i;

    if (arbp == (struct arb_specific *)0) {
	bu_log("arb(%s): no faces\n", stp->st_name);
	return BG_CLASSIFY_UNIMPLEMENTED;
    }

    for (i = 0; i < arbp->arb_nmfaces; i++) {
	if (bg_hlf_class(arbp->arb_face[i].peqn, min, max, tol) == BG_CLASSIFY_OUTSIDE)
	    return BG_CLASSIFY_OUTSIDE;
    }

    /* FIXME: We need to test for BG_CLASSIFY_INSIDE vs. BG_CLASSIFY_OVERLAPPING! */
    return BG_CLASSIFY_UNIMPLEMENTED; /* let the caller assume the worst */
}

/**
 * Import an ARB8 from the database format to the internal format.
 * There are two parts to this: First, the database is presently
 * single precision binary floating point.  Second, the ARB in the
 * database is represented as a vector from the origin to the first
 * point, and 7 vectors from the first point to the remaining points.
 * In 1979 it seemed like a good idea...
 *
 * Convert from vector to point notation by rotating each vector and
 * adding in the base vector.
 */
C_DECL int
rt_arb_import4(struct rt_db_internal *ip, const struct bu_external *ep, register const fastf_t *mat, const struct db_i *dbip)
{
    struct rt_arb_internal *aip;
    union record *rp;
    register int i;
    vect_t work;
    fastf_t vec[3*8];

    BU_CK_EXTERNAL(ep);
    if (dbip) RT_CK_DBI(dbip);

    rp = (union record *)ep->ext_buf;
    /* Check record type */
    if (rp->u_id != ID_SOLID) {
	bu_log("rt_arb_import4: defective record, id=x%x\n", rp->u_id);
	return -1;
    }

    RT_CK_DB_INTERNAL(ip);
    ip->idb_major_type = DB5_MAJORTYPE_BRLCAD;
    ip->idb_type = ID_ARB8;
    ip->idb_meth = &OBJ[ID_ARB8];
    BU_ALLOC(ip->idb_ptr, struct rt_arb_internal);

    aip = (struct rt_arb_internal *)ip->idb_ptr;
    aip->magic = RT_ARB_INTERNAL_MAGIC;

    /* Convert from database to internal format */
    int cflag = (dbip && dbip->i->dbi_version < 0) ? 1 : 0;
    flip_fastf_float(vec, rp->s.s_values, 8, cflag);

    /*
     * Convert from vector notation (in database) to point notation.
     */
    if (mat == NULL) mat = bn_mat_identity;
    MAT4X3PNT(aip->pt[0], mat, &vec[0]);

    for (i = 1; i < 8; i++) {
	VADD2(work, &vec[0*3], &vec[i*3]);
	MAT4X3PNT(aip->pt[i], mat, work);
    }
    return 0;			/* OK */
}


C_DECL int
rt_arb_export4(struct bu_external *ep, const struct rt_db_internal *ip, double local2mm, const struct db_i *dbip)
{
    struct rt_arb_internal *aip;
    union record *rec;
    register int i;

    RT_CK_DB_INTERNAL(ip);
    if (dbip) RT_CK_DBI(dbip);

    if (ip->idb_type != ID_ARB8) return -1;
    aip = (struct rt_arb_internal *)ip->idb_ptr;
    RT_ARB_CK_MAGIC(aip);

    BU_CK_EXTERNAL(ep);
    ep->ext_nbytes = sizeof(union record);
    ep->ext_buf = (uint8_t *)bu_malloc(ep->ext_nbytes, "arb external");
    rec = (union record *)ep->ext_buf;

    rec->s.s_id = ID_SOLID;
    rec->s.s_type = GENARB8;

    /* NOTE: This also converts to dbfloat_t */
    VSCALE(&rec->s.s_values[3*0], aip->pt[0], local2mm);
    for (i = 1; i < 8; i++) {
	VSUB2SCALE(&rec->s.s_values[3*i],
		   aip->pt[i], aip->pt[0], local2mm);
    }
    return 0;
}

C_DECL int
rt_arb_mat(struct rt_db_internal *rop, const mat_t mat, const struct rt_db_internal *ip)
{
    if (!rop || !ip || !mat)
	return BRLCAD_OK;

    struct rt_arb_internal *tip = (struct rt_arb_internal *)ip->idb_ptr;
    RT_ARB_CK_MAGIC(tip);
    struct rt_arb_internal *top = (struct rt_arb_internal *)rop->idb_ptr;
    RT_ARB_CK_MAGIC(top);

    point_t pt[8];
    for (int i = 0; i < 8; i++)
	VMOVE(pt[i], tip->pt[i]);
    for (int i = 0; i < 8; i++)
	MAT4X3PNT(top->pt[i], mat, pt[i]);

    return BRLCAD_OK;
}


static int
arb_affine_frame(mat_t canonical_to_input, mat_t input_to_canonical,
		 const struct rt_arb_internal *arb, const struct bn_tol *tol)
{
    vect_t first, second, third;
    vect_t cross;
    fastf_t first_mag = 0.0;
    fastf_t cross_mag = 0.0;
    int first_index = -1;
    int second_index = -1;
    int third_index = -1;

    for (int i = 1; i < 8; i++) {
	VSUB2(first, arb->pt[i], arb->pt[0]);
	first_mag = MAGNITUDE(first);
	if (first_mag > tol->dist) {
	    first_index = i;
	    break;
	}
    }
    if (first_index < 0)
	return 0;

    for (int i = first_index + 1; i < 8; i++) {
	fastf_t second_mag;
	VSUB2(second, arb->pt[i], arb->pt[0]);
	second_mag = MAGNITUDE(second);
	if (second_mag <= tol->dist)
	    continue;
	VCROSS(cross, first, second);
	cross_mag = MAGNITUDE(cross);
	if (cross_mag > first_mag * second_mag * tol->perp) {
	    second_index = i;
	    break;
	}
    }
    if (second_index < 0)
	return 0;

    for (int i = second_index + 1; i < 8; i++) {
	fastf_t third_mag;
	VSUB2(third, arb->pt[i], arb->pt[0]);
	third_mag = MAGNITUDE(third);
	if (third_mag <= tol->dist)
	    continue;
	if (fabs(VDOT(third, cross)) > third_mag * cross_mag * tol->perp) {
	    third_index = i;
	    break;
	}
    }
    if (third_index < 0)
	return 0;

    VSUB2(first, arb->pt[first_index], arb->pt[0]);
    VSUB2(second, arb->pt[second_index], arb->pt[0]);
    VSUB2(third, arb->pt[third_index], arb->pt[0]);
    MAT_IDN(canonical_to_input);
    canonical_to_input[0] = first[X];
    canonical_to_input[4] = first[Y];
    canonical_to_input[8] = first[Z];
    canonical_to_input[1] = second[X];
    canonical_to_input[5] = second[Y];
    canonical_to_input[9] = second[Z];
    canonical_to_input[2] = third[X];
    canonical_to_input[6] = third[Y];
    canonical_to_input[10] = third[Z];
    MAT_DELTAS_VEC(canonical_to_input, arb->pt[0]);

    return bn_mat_inverse(input_to_canonical, canonical_to_input);
}


static int
arb_rigid_frame(mat_t canonical_to_input, mat_t input_to_canonical,
		const struct rt_arb_internal *arb, const struct bn_tol *tol,
		enum rt_canonicalize_mode mode)
{
    vect_t xaxis, yaxis, zaxis;
    fastf_t longest_sq = 0.0;
    fastf_t widest_sq = 0.0;
    fastf_t highest = 0.0;
    fastf_t uniform_scale = 1.0;
    int x_index = -1;
    int y_index = -1;
    int z_index = -1;

    for (int i = 1; i < 8; i++) {
	vect_t delta;
	fastf_t distance_sq;
	VSUB2(delta, arb->pt[i], arb->pt[0]);
	distance_sq = MAGSQ(delta);
	if (distance_sq > longest_sq + tol->dist_sq) {
	    longest_sq = distance_sq;
	    x_index = i;
	}
    }
    if (x_index < 0 || longest_sq <= tol->dist_sq)
	return 0;
    VSUB2(xaxis, arb->pt[x_index], arb->pt[0]);
    VUNITIZE(xaxis);

    for (int i = 1; i < 8; i++) {
	vect_t delta, perpendicular;
	fastf_t width_sq;
	VSUB2(delta, arb->pt[i], arb->pt[0]);
	VJOIN1(perpendicular, delta, -VDOT(delta, xaxis), xaxis);
	width_sq = MAGSQ(perpendicular);
	if (width_sq > widest_sq + tol->dist_sq) {
	    widest_sq = width_sq;
	    VMOVE(yaxis, perpendicular);
	    y_index = i;
	}
    }
    if (y_index < 0 || widest_sq <= tol->dist_sq)
	return 0;
    VUNITIZE(yaxis);
    VCROSS(zaxis, xaxis, yaxis);

    for (int i = 1; i < 8; i++) {
	vect_t delta;
	fastf_t height;
	VSUB2(delta, arb->pt[i], arb->pt[0]);
	height = fabs(VDOT(delta, zaxis));
	if (height > highest + tol->dist) {
	    highest = height;
	    z_index = i;
	}
    }
    if (z_index < 0 || highest <= tol->dist)
	return 0;
    {
	vect_t delta;
	VSUB2(delta, arb->pt[z_index], arb->pt[0]);
	if (VDOT(delta, zaxis) < 0.0) {
	    VREVERSE(yaxis, yaxis);
	    VREVERSE(zaxis, zaxis);
	}
    }

    if (mode == RT_CANONICALIZE_SIMILARITY) {
	fastf_t diameter_sq = 0.0;
	for (int i = 0; i < 7; i++) {
	    for (int j = i + 1; j < 8; j++) {
		vect_t delta;
		VSUB2(delta, arb->pt[j], arb->pt[i]);
		diameter_sq = fmax(diameter_sq, MAGSQ(delta));
	    }
	}
	uniform_scale = sqrt(diameter_sq);
	if (uniform_scale <= tol->dist)
	    return 0;
    }

    MAT_IDN(canonical_to_input);
    canonical_to_input[0] = xaxis[X];
    canonical_to_input[4] = xaxis[Y];
    canonical_to_input[8] = xaxis[Z];
    canonical_to_input[1] = yaxis[X];
    canonical_to_input[5] = yaxis[Y];
    canonical_to_input[9] = yaxis[Z];
    canonical_to_input[2] = zaxis[X];
    canonical_to_input[6] = zaxis[Y];
    canonical_to_input[10] = zaxis[Z];
    MAT_DELTAS_VEC(canonical_to_input, arb->pt[0]);
    canonical_to_input[15] = 1.0 / uniform_scale;
    canonical_to_input[3] /= uniform_scale;
    canonical_to_input[7] /= uniform_scale;
    canonical_to_input[11] /= uniform_scale;

    return bn_mat_inverse(input_to_canonical, canonical_to_input);
}


C_DECL int
rt_arb_canonicalize(struct rt_db_internal *canonical,
		    mat_t canonical_to_input,
		    const struct rt_db_internal *input,
		    const struct bn_tol *tol,
		    enum rt_canonicalize_mode mode)
{
    const struct rt_arb_internal *aip;
    struct rt_arb_internal *caip;
    mat_t input_to_canonical;
    int frame_ok;
    int validation_issues = 0;

    if (!canonical || !canonical_to_input || !input || !tol)
	return RT_CANONICALIZE_ERROR;
    if (mode < RT_CANONICALIZE_RIGID || mode > RT_CANONICALIZE_AFFINE)
	return RT_CANONICALIZE_ERROR;
    if (input->idb_type != ID_ARB8)
	return RT_CANONICALIZE_ERROR;

    aip = (const struct rt_arb_internal *)input->idb_ptr;
    RT_ARB_CK_MAGIC(aip);
    for (int i = 0; i < 8; i++) {
	if (!isfinite(aip->pt[i][X]) || !isfinite(aip->pt[i][Y]) ||
	    !isfinite(aip->pt[i][Z]))
	    return RT_CANONICALIZE_ERROR;
    }
    (void)rt_arb_validate(NULL, aip, tol, &validation_issues);
    /* Historic databases contain usable non-standard vertex encodings.  The
     * index-stable factorization preserves those encodings exactly. */
    if (validation_issues & ~RT_ARB_VALIDATE_NONSTANDARD)
	return RT_CANONICALIZE_ERROR;

    if (mode == RT_CANONICALIZE_AFFINE)
	frame_ok = arb_affine_frame(canonical_to_input, input_to_canonical, aip, tol);
    else
	frame_ok = arb_rigid_frame(canonical_to_input, input_to_canonical,
	    aip, tol, mode);
    if (!frame_ok)
	return RT_CANONICALIZE_ERROR;

    canonical->idb_major_type = DB5_MAJORTYPE_BRLCAD;
    canonical->idb_minor_type = ID_ARB8;
    canonical->idb_meth = &OBJ[ID_ARB8];
    BU_ALLOC(canonical->idb_ptr, struct rt_arb_internal);
    caip = (struct rt_arb_internal *)canonical->idb_ptr;
    caip->magic = RT_ARB_INTERNAL_MAGIC;
    for (int i = 0; i < 8; i++)
	MAT4X3PNT(caip->pt[i], input_to_canonical, aip->pt[i]);

    return RT_CANONICALIZE_OK;
}


/**
 * Import an arb from the db5 format and convert to the internal
 * structure.  Code duplicated from rt_arb_import4() with db5 help from
 * g_ell.c
 */
C_DECL int
rt_arb_import5(struct rt_db_internal *ip, const struct bu_external *ep, register const fastf_t *mat, const struct db_i *dbip)
{
    struct rt_arb_internal *aip;
    register int i;

    /* must be double for import and export */
    double vec[3*8];

    RT_CK_DB_INTERNAL(ip);
    BU_CK_EXTERNAL(ep);
    if (dbip) RT_CK_DBI(dbip);

    BU_ASSERT(ep->ext_nbytes == SIZEOF_NETWORK_DOUBLE * 3*8);

    ip->idb_major_type = DB5_MAJORTYPE_BRLCAD;
    ip->idb_type = ID_ARB8;
    ip->idb_meth = &OBJ[ID_ARB8];
    BU_ALLOC(ip->idb_ptr, struct rt_arb_internal);

    aip = (struct rt_arb_internal *)ip->idb_ptr;
    aip->magic = RT_ARB_INTERNAL_MAGIC;

    /* Convert from database (network) to internal (host) format */
    bu_cv_ntohd((unsigned char *)vec, ep->ext_buf, 8*3);
    if (mat == NULL) mat = bn_mat_identity;
    for (i = 0; i < 8; i++)
	VMOVE(aip->pt[i], &vec[i*3]);

    /* Apply modeling transformations */
    return rt_arb_mat(ip, mat, ip);
}


C_DECL int
rt_arb_export5(struct bu_external *ep, const struct rt_db_internal *ip, double local2mm, const struct db_i *dbip)
{
    struct rt_arb_internal *aip;
    register int i;

    /* must be double for import and export */
    double vec[ELEMENTS_PER_VECT*8];

    RT_CK_DB_INTERNAL(ip);
    if (dbip) RT_CK_DBI(dbip);

    if (ip->idb_type != ID_ARB8) return -1;
    aip = (struct rt_arb_internal *)ip->idb_ptr;
    RT_ARB_CK_MAGIC(aip);

    BU_CK_EXTERNAL(ep);
    ep->ext_nbytes = SIZEOF_NETWORK_DOUBLE * 8 * ELEMENTS_PER_VECT;
    ep->ext_buf = (uint8_t *)bu_malloc(ep->ext_nbytes, "arb external");
    for (i = 0; i < 8; i++) {
	VSCALE(&vec[i*ELEMENTS_PER_VECT], aip->pt[i], local2mm);
    }
    bu_cv_htond(ep->ext_buf, (unsigned char *)vec, 8*ELEMENTS_PER_VECT);
    return 0;
}


/**
 * Make human-readable formatted presentation of this solid.  First
 * line describes type of solid.  Additional lines are indented one
 * tab, and give parameter values.
 */
C_DECL int
rt_arb_describe(struct bu_vls *str, const struct rt_db_internal *ip, int verbose, double mm2local)
{
    struct rt_arb_internal *aip = NULL;
    char buf[256] = {0};
    int i = 0;
    int arb_type = -1;
    struct bn_tol tmp_tol;	/* temporary tolerance */

    if (!str || !ip) return 0;
    RT_CK_DB_INTERNAL(ip);
    aip = (struct rt_arb_internal *)ip->idb_ptr;
    RT_ARB_CK_MAGIC(aip);

    tmp_tol.magic = BN_TOL_MAGIC;
    tmp_tol.dist = 0.0001; /* to get old behavior of rt_arb_std_type() */
    tmp_tol.dist_sq = tmp_tol.dist * tmp_tol.dist;
    tmp_tol.perp = 1e-5;
    tmp_tol.para = 1 - tmp_tol.perp;

    arb_type = rt_arb_std_type(ip, &tmp_tol);

    if (!arb_type) {

	bu_vls_strcat(str, "ARB8\n");

	/* Use 1-based numbering, to match vertex labels in MGED */
	sprintf(buf, "\t1 (%g, %g, %g)\n",
		INTCLAMP(aip->pt[0][X] * mm2local),
		INTCLAMP(aip->pt[0][Y] * mm2local),
		INTCLAMP(aip->pt[0][Z] * mm2local));
	bu_vls_strcat(str, buf);

	if (!verbose) return 0;

	for (i = 1; i < 8; i++) {
	    sprintf(buf, "\t%d (%g, %g, %g)\n", i+1,
		    INTCLAMP(aip->pt[i][X] * mm2local),
		    INTCLAMP(aip->pt[i][Y] * mm2local),
		    INTCLAMP(aip->pt[i][Z] * mm2local));
	    bu_vls_strcat(str, buf);
	}
    } else {
	sprintf(buf, "ARB%d\n", arb_type);
	bu_vls_strcat(str, buf);
	switch (arb_type) {
	    case ARB8:
		for (i = 0; i < 8; i++) {
		    sprintf(buf, "\t%d (%g, %g, %g)\n", i+1,
			    INTCLAMP(aip->pt[i][X] * mm2local),
			    INTCLAMP(aip->pt[i][Y] * mm2local),
			    INTCLAMP(aip->pt[i][Z] * mm2local));
		    bu_vls_strcat(str, buf);
		}
		break;
	    case ARB7:
		for (i = 0; i < 7; i++) {
		    sprintf(buf, "\t%d (%g, %g, %g)\n", i+1,
			    INTCLAMP(aip->pt[i][X] * mm2local),
			    INTCLAMP(aip->pt[i][Y] * mm2local),
			    INTCLAMP(aip->pt[i][Z] * mm2local));
		    bu_vls_strcat(str, buf);
		}
		break;
	    case ARB6:
		for (i = 0; i < 5; i++) {
		    sprintf(buf, "\t%d (%g, %g, %g)\n", i+1,
			    INTCLAMP(aip->pt[i][X] * mm2local),
			    INTCLAMP(aip->pt[i][Y] * mm2local),
			    INTCLAMP(aip->pt[i][Z] * mm2local));
		    bu_vls_strcat(str, buf);
		}
		/* skips pt[5] */
		sprintf(buf, "\t6 (%g, %g, %g)\n",
			INTCLAMP(aip->pt[6][X] * mm2local),
			INTCLAMP(aip->pt[6][Y] * mm2local),
			INTCLAMP(aip->pt[6][Z] * mm2local));
		bu_vls_strcat(str, buf);
		break;
	    case ARB5:
		for (i = 0; i < 5; i++) {
		    sprintf(buf, "\t%d (%g, %g, %g)\n", i+1,
			    INTCLAMP(aip->pt[i][X] * mm2local),
			    INTCLAMP(aip->pt[i][Y] * mm2local),
			    INTCLAMP(aip->pt[i][Z] * mm2local));
		    bu_vls_strcat(str, buf);
		}
		break;
	    case ARB4:
		for (i = 0; i < 3; i++) {
		    sprintf(buf, "\t%d (%g, %g, %g)\n", i+1,
			    INTCLAMP(aip->pt[i][X] * mm2local),
			    INTCLAMP(aip->pt[i][Y] * mm2local),
			    INTCLAMP(aip->pt[i][Z] * mm2local));
		    bu_vls_strcat(str, buf);
		}
		/* skips pt[3] */
		sprintf(buf, "\t4 (%g, %g, %g)\n",
			INTCLAMP(aip->pt[4][X] * mm2local),
			INTCLAMP(aip->pt[4][Y] * mm2local),
			INTCLAMP(aip->pt[4][Z] * mm2local));
		bu_vls_strcat(str, buf);
		break;
	}
    }
    return 0;
}


/**
 * Create a default arb at point 'origin', scaled by 'scale'.
 * 'variants' are stored as ID_ARB8; the variant switch selects which points
 *   are collapsed.
 */
C_DECL int
rt_arb_make(const struct rt_functab *ftp, struct rt_db_internal *intern, const char *variant, const point_t origin, double scale)
{
    struct rt_arb_internal *arb_ip;
    size_t i;

    intern->idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern->idb_type = ID_ARB8;
    BU_ASSERT(&OBJ[intern->idb_type] == ftp);
    intern->idb_meth = ftp;

    BU_ALLOC(arb_ip, struct rt_arb_internal);
    intern->idb_ptr = (void *)arb_ip;
    arb_ip->magic = RT_ARB_INTERNAL_MAGIC;

    VSET(arb_ip->pt[0],
	 origin[X] + 0.5*scale,
	 origin[Y] - 0.5*scale,
	 origin[Z] - 0.5*scale);
    for (i = 1; i < 8; i++)
	VMOVE(arb_ip->pt[i], arb_ip->pt[0]);

    /* switch on variant type */
    if (BU_STR_EQUAL(variant, "arb7")) {
	/* NOTE: for some reason we scale origin[Z] by .25 instead of .5 like
	 * everything else. But this dates back to commit 58501018 */
	VSET(arb_ip->pt[0],
	     origin[X] + 0.5*scale,
	     origin[Y] - 0.5*scale,
	     origin[Z] - 0.25*scale);
	for (i = 1; i < 8; i++)
	    VMOVE(arb_ip->pt[i], arb_ip->pt[0]);
	arb_ip->pt[1][Y] += scale;
	arb_ip->pt[2][Y] += scale;
	arb_ip->pt[2][Z] += scale;
	arb_ip->pt[3][Z] += 0.5*scale;
	for (i = 4; i < 8; i++)
	    arb_ip->pt[i][X] -= scale;
	arb_ip->pt[5][Y] += scale;
	arb_ip->pt[6][Y] += scale;
	arb_ip->pt[6][Z] += 0.5*scale;
    } else if (BU_STR_EQUAL(variant, "arb6")) {
	arb_ip->pt[1][Y] += scale;
	arb_ip->pt[2][Y] += scale;
	arb_ip->pt[2][Z] += scale;
	arb_ip->pt[3][Z] += scale;
	for (i = 4; i < 8; i++)
	    arb_ip->pt[i][X] -= scale;
	arb_ip->pt[4][Y] += 0.5*scale;
	arb_ip->pt[5][Y] += 0.5*scale;
	arb_ip->pt[6][Y] += 0.5*scale;
	arb_ip->pt[6][Z] += scale;
	arb_ip->pt[7][Y] += 0.5*scale;
	arb_ip->pt[7][Z] += scale;
    } else if (BU_STR_EQUAL(variant, "arb5")) {
	arb_ip->pt[1][Y] += scale;
	arb_ip->pt[2][Y] += scale;
	arb_ip->pt[2][Z] += scale;
	arb_ip->pt[3][Z] += scale;
	for (i = 4; i < 8; i++)
	{
	    arb_ip->pt[i][X] -= scale;
	    arb_ip->pt[i][Y] += 0.5*scale;
	    arb_ip->pt[i][Z] += 0.5*scale;
	}
    } else if (BU_STR_EQUAL(variant, "arb4")) {
	arb_ip->pt[1][Y] += scale;
	arb_ip->pt[2][Y] += scale;
	arb_ip->pt[2][Z] += scale;
	for (i = 4; i < 8; i++)
	{
	    arb_ip->pt[i][X] -= scale;
	    arb_ip->pt[i][Y] += scale;
	}
    } else {
	/* default arb8 - also silently catches rpp / NULL / (unknown) */
	arb_ip->pt[1][Y] += scale;
	arb_ip->pt[2][Y] += scale;
	arb_ip->pt[2][Z] += scale;
	arb_ip->pt[3][Z] += scale;
	for (i = 4; i < 8; i++)
	    arb_ip->pt[i][X] -= scale;
	arb_ip->pt[5][Y] += scale;
	arb_ip->pt[6][Y] += scale;
	arb_ip->pt[6][Z] += scale;
	arb_ip->pt[7][Z] += scale;
    }

    return BRLCAD_OK;
}


/**
 * Free the storage associated with the rt_db_internal version of this
 * solid.
 */
C_DECL void
rt_arb_ifree(struct rt_db_internal *ip)
{
    RT_CK_DB_INTERNAL(ip);
    bu_free(ip->idb_ptr, "arb ifree");
    ip->idb_ptr = (void *)NULL;
}


/*
 * Build the equiv_pts[] map for an ARB: maps each of the 8 encoded vertex
 * indices to the lowest-numbered index whose vertex is within tol_sq of it.
 */
static void
arb_build_equiv_pts(const struct rt_arb_internal *arb, fastf_t tol_sq, int equiv_pts[8])
{
    int i, j;
    equiv_pts[0] = 0;
    for (i = 1; i < 8; i++) {
	vect_t work;
	equiv_pts[i] = i;
	for (j = i - 1; j >= 0; j--) {
	    VSUB2(work, arb->pt[i], arb->pt[j]);
	    if (MAGSQ(work) < tol_sq) {
		equiv_pts[i] = equiv_pts[j];
		break;
	    }
	}
    }
}


/*
 * Return non-zero unless duplicate vertices follow the public ARB storage
 * contract.  Comparing the tolerance-aware equivalence map distinguishes
 * geometrically equivalent permutations that break table-driven operations.
 */
int
rt_arb_nonstandard_encoding(const struct rt_arb_internal *arb, fastf_t tol_sq)
{
    static const int standard_equiv[ARB8 - ARB4 + 1][ARB8] = {
	{0, 1, 2, 0, 4, 4, 4, 4},
	{0, 1, 2, 3, 4, 4, 4, 4},
	{0, 1, 2, 3, 4, 4, 6, 6},
	{0, 1, 2, 3, 4, 5, 6, 4},
	{0, 1, 2, 3, 4, 5, 6, 7}
    };
    int equiv_pts[ARB8];
    int unique_count = 0;
    int i;

    arb_build_equiv_pts(arb, tol_sq, equiv_pts);

    for (i = 0; i < ARB8; i++) {
	if (equiv_pts[i] == i)
	    unique_count++;
    }

    if (unique_count < ARB4 || unique_count > ARB8)
	return 1;

    for (i = 0; i < ARB8; i++) {
	if (equiv_pts[i] != standard_equiv[unique_count - ARB4][i])
	    return 1;
    }

    return 0;
}


/*
 * Compute the 3-D convex hull of the unique vertices in an ARB.
 *
 * Unique vertices are extracted via equiv_pts mapping.  bg_3d_chull is called
 * to produce a triangulated hull.  Each input unique vertex is then verified
 * to lie on the hull surface (not strictly interior); if any is strictly
 * inside all hull face half-spaces, the ARB is concave/invalid.
 *
 * Returns:
 *   0  on success; *out_faces, *out_verts, *out_num_faces, *out_num_verts set.
 *  -1  hull computation failed or degenerate (caller should fall back gracefully).
 *  -2  at least one input vertex is interior to the hull (invalid concave ARB).
 *
 * On success the caller is responsible for bu_free(*out_faces) and
 * bu_free(*out_verts).
 */
static int
arb_chull_compute(const struct rt_arb_internal *arb, fastf_t tol_sq,
		  int **out_faces, int *out_num_faces,
		  point_t **out_verts, int *out_num_verts)
{
    int equiv_pts[8];
    point_t unique_pts[8];
    int num_unique = 0;
    int i, dim;
    fastf_t tol_dist;

    *out_faces = NULL;
    *out_verts = NULL;
    *out_num_faces = 0;
    *out_num_verts = 0;

    arb_build_equiv_pts(arb, tol_sq, equiv_pts);

    /* Collect one copy of each geometrically-distinct vertex.
     * NOTE: the index must be captured before incrementing num_unique so
     * that VMOVE (which evaluates its first argument once per component)
     * always writes to the same array slot. */
    for (i = 0; i < 8; i++) {
	if (equiv_pts[i] == i) {
	    VMOVE(unique_pts[num_unique], arb->pt[i]);
	    num_unique++;
	}
    }

    if (num_unique < 4) {
	bu_log("arb: too few unique vertices (%d) for convex hull\n", num_unique);
	return -1;
    }

    dim = bg_3d_chull(out_faces, out_num_faces, out_verts, out_num_verts,
		      (const point_t *)unique_pts, num_unique);

    if (dim < 3 || !(*out_faces) || !(*out_verts) || *out_num_faces <= 0) {
	bu_log("arb: convex hull computation failed or degenerate\n");
	bu_free(*out_faces, "arb chull faces");
	bu_free(*out_verts, "arb chull verts");
	*out_faces = NULL;
	*out_verts = NULL;
	return -1;
    }

    /* Verify every unique input vertex lies on the hull surface (not interior).
     *
     * A vertex is "on the hull" if there exists at least one hull face whose
     * outward half-plane contains it (signed distance d >= -tol).  A vertex
     * that is strictly interior would be on the negative side of every face
     * plane.  This plane-based test is more robust than coordinate matching
     * against the hull vertex buffer, because it tolerates small floating-point
     * differences without requiring the hull library to return exact copies of
     * the input coordinates. */
    tol_dist = sqrt(tol_sq);
    for (i = 0; i < num_unique; i++) {
	int fi;
	int on_hull = 0;

	for (fi = 0; fi < *out_num_faces && !on_hull; fi++) {
	    point_t *fv0 = &(*out_verts)[(*out_faces)[3*fi+0]];
	    point_t *fv1 = &(*out_verts)[(*out_faces)[3*fi+1]];
	    point_t *fv2 = &(*out_verts)[(*out_faces)[3*fi+2]];
	    vect_t e1, e2, n, diff;
	    fastf_t nmag, d;

	    VSUB2(e1, *fv1, *fv0);
	    VSUB2(e2, *fv2, *fv0);
	    VCROSS(n, e1, e2);   /* outward normal (CCW winding) */
	    nmag = MAGNITUDE(n);
	    if (nmag <= 0.0) continue;

	    VSUB2(diff, unique_pts[i], *fv0);
	    d = VDOT(n, diff);

	    /* d / nmag is the signed distance from the face plane.
	     * Positive means outside (outward side), zero means on the plane.
	     * Use -tol_dist as the threshold to absorb rounding errors. */
	    if (d >= -tol_dist * nmag)
		on_hull = 1;
	}

	if (!on_hull) {
	    bu_log("arb: non-standard encoding has interior vertex — invalid ARB shape\n");
	    bu_free(*out_faces, "arb chull faces");
	    bu_free(*out_verts, "arb chull verts");
	    *out_faces = NULL;
	    *out_verts = NULL;
	    return -2;
	}
    }

    return 0;
}


static int
arb_collect_unique_points(const struct rt_arb_internal *arb, fastf_t tol_sq, point_t unique_pts[8])
{
    int equiv_pts[8];
    int num_unique = 0;

    arb_build_equiv_pts(arb, tol_sq, equiv_pts);

    for (int i = 0; i < 8; i++) {
	if (equiv_pts[i] == i) {
	    VMOVE(unique_pts[num_unique], arb->pt[i]);
	    num_unique++;
	}
    }

    return num_unique;
}


static void
arb_make_candidate(struct rt_arb_internal *candidate, const point_t src[8], int nsrc, const int perm[8])
{
    candidate->magic = RT_ARB_INTERNAL_MAGIC;

    switch (nsrc) {
	case 4:
	    VMOVE(candidate->pt[0], src[perm[0]]);
	    VMOVE(candidate->pt[1], src[perm[1]]);
	    VMOVE(candidate->pt[2], src[perm[2]]);
	    VMOVE(candidate->pt[3], src[perm[0]]);
	    VMOVE(candidate->pt[4], src[perm[3]]);
	    VMOVE(candidate->pt[5], src[perm[3]]);
	    VMOVE(candidate->pt[6], src[perm[3]]);
	    VMOVE(candidate->pt[7], src[perm[3]]);
	    break;
	case 5:
	    for (int i = 0; i < 5; i++)
		VMOVE(candidate->pt[i], src[perm[i]]);
	    VMOVE(candidate->pt[5], src[perm[4]]);
	    VMOVE(candidate->pt[6], src[perm[4]]);
	    VMOVE(candidate->pt[7], src[perm[4]]);
	    break;
	case 6:
	    VMOVE(candidate->pt[0], src[perm[0]]);
	    VMOVE(candidate->pt[1], src[perm[1]]);
	    VMOVE(candidate->pt[2], src[perm[2]]);
	    VMOVE(candidate->pt[3], src[perm[3]]);
	    VMOVE(candidate->pt[4], src[perm[4]]);
	    VMOVE(candidate->pt[5], src[perm[4]]);
	    VMOVE(candidate->pt[6], src[perm[5]]);
	    VMOVE(candidate->pt[7], src[perm[5]]);
	    break;
	case 7:
	    for (int i = 0; i < 7; i++)
		VMOVE(candidate->pt[i], src[perm[i]]);
	    VMOVE(candidate->pt[7], src[perm[4]]);
	    break;
	case 8:
	    for (int i = 0; i < 8; i++)
		VMOVE(candidate->pt[i], src[perm[i]]);
	    break;
	default:
	    break;
    }
}


static fastf_t
arb_repair_score(const struct rt_arb_internal *candidate, const struct rt_arb_internal *arb)
{
    fastf_t score = 0.0;

    for (int i = 0; i < 8; i++) {
	vect_t diff;
	VSUB2(diff, candidate->pt[i], arb->pt[i]);
	score += MAGSQ(diff);
    }

    return score;
}


/* Validation checks coplanarity without privileging any three corners.
 * Ray prep uses the first three distinct corners in face order. Two
 * valid permutations can therefore disagree at the fourth corner. */
static int
arb_repair_fits_planes(struct rt_arb_internal *candidate, const struct bn_tol *tol)
{
    struct prep_arb pa;
    memset(&pa, 0, sizeof(pa));
    pa.pa_tol_sq = tol->dist_sq;
    if (rt_arb_mk_planes(&pa, candidate, "(repair)") < 0)
	return 0;

    for (int i = 0; i < pa.pa_faces; ++i) {
	if (pa.pa_npts[i] != 4)
	    continue;
	const fastf_t *fourth = candidate->pt[pa.pa_pindex[3][i]];
	if (fabs(DIST_PNT_PLANE(fourth, pa.pa_face[i].peqn)) > tol->dist)
	    return 0;
    }
    return 1;
}


static int
arb_try_permutations(struct rt_arb_internal *best_arb, fastf_t *best_score,
		     const point_t src[8], int nsrc, const struct rt_arb_internal *arb,
		     const struct bn_tol *tol, int depth, int used[8], int perm[8])
{
    int found = 0;

    if (depth == nsrc) {
	struct rt_arb_internal candidate;
	int issues = 0;

	arb_make_candidate(&candidate, src, nsrc, perm);
	(void)rt_arb_validate(NULL, &candidate, tol, &issues);
	if (!issues) {
	    const fastf_t score = arb_repair_score(&candidate, arb);
	    int better = score < *best_score;
	    /* Inverse permutations can sum the same eight squared
	     * lengths in different orders. Resolve only rounding ties. */
	    const double roundoff = 8.0 * DBL_EPSILON * score;
	    if (isfinite(score) && isfinite(*best_score) && fabs(score - *best_score) <= roundoff) {
		const int fit = arb_repair_fits_planes(&candidate, tol);
		if (fit != arb_repair_fits_planes(best_arb, tol))
		    better = fit;
	    }
	    if (better) {
		memcpy(best_arb, &candidate, sizeof(struct rt_arb_internal));
		*best_score = score;
	    }
	    return 1;
	}
	return 0;
    }

    for (int i = 0; i < nsrc; i++) {
	if (used[i])
	    continue;
	used[i] = 1;
	perm[depth] = i;
	if (arb_try_permutations(best_arb, best_score, src, nsrc, arb, tol, depth + 1, used, perm))
	    found = 1;
	used[i] = 0;
    }

    return found;
}


static int
arb_try_repair_points(struct rt_arb_internal *out_arb, const point_t src[8], int nsrc,
		      const struct rt_arb_internal *arb, const struct bn_tol *tol)
{
    int used[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    int perm[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    fastf_t best_score = INFINITY;

    if (nsrc < 4 || nsrc > 8)
	return -1;

    if (!arb_try_permutations(out_arb, &best_score, src, nsrc, arb, tol, 0, used, perm))
	return -1;

    return nsrc;
}


static fastf_t
arb_point_span(const point_t pts[8], int npts)
{
    point_t min, max;

    if (npts <= 0)
	return 0.0;

    VMOVE(min, pts[0]);
    VMOVE(max, pts[0]);
    for (int i = 1; i < npts; i++)
	VMINMAX(min, max, pts[i]);

    return DIST_PNT_PNT(min, max);
}


static int
arb_hull_volume_points(fastf_t *volume, const point_t pts[8], int npts, fastf_t tol_sq)
{
    int *faces = NULL;
    int num_faces = 0;
    point_t *verts = NULL;
    int num_verts = 0;
    fastf_t signed_vol = 0.0;
    int dim;

    *volume = 0.0;

    if (npts < 4 || npts > 8)
	return -1;

    dim = bg_3d_chull(&faces, &num_faces, &verts, &num_verts, (const point_t *)pts, npts);
    if (dim < 3 || !faces || !verts || num_faces <= 0 || num_verts < 4) {
	bu_free(faces, "arb repair volume hull faces");
	bu_free(verts, "arb repair volume hull verts");
	return -1;
    }

    for (int fi = 0; fi < num_faces; fi++) {
	vect_t cross;
	VCROSS(cross, verts[faces[3*fi+1]], verts[faces[3*fi+2]]);
	signed_vol += VDOT(verts[faces[3*fi+0]], cross);
    }

    *volume = fabs(signed_vol) / 6.0;

    bu_free(faces, "arb repair volume hull faces");
    bu_free(verts, "arb repair volume hull verts");

    if (*volume <= sqrt(tol_sq) * sqrt(tol_sq) * sqrt(tol_sq))
	return -1;

    return 0;
}


static int
arb_fit_candidate_planes(plane_t planes[6], const struct rt_arb_internal *candidate, int cgtype, const struct bn_tol *tol)
{
    const int arb_faces[5][24] = rt_arb_faces;
    int type = cgtype - ARB4;

    if (type < 0 || type > 4)
	return -1;

    for (int f = 0; f < 6; f++) {
	const int *face = &arb_faces[type][f*4];
	point_t pts[4];
	point_t center;
	vect_t normal;
	int npts = 0;

	if (face[0] == -1)
	    break;

	for (int i = 0; i < 4; i++) {
	    int dup = 0;
	    if (face[i] < 0)
		continue;
	    for (int j = 0; j < npts; j++) {
		if (VNEAR_EQUAL(candidate->pt[face[i]], pts[j], tol->dist)) {
		    dup = 1;
		    break;
		}
	    }
	    if (!dup) {
		VMOVE(pts[npts], candidate->pt[face[i]]);
		npts++;
	    }
	}

	if (npts < 3)
	    return -1;

	if (npts == 3) {
	    if (bg_make_plane_3pnts(planes[f], pts[0], pts[1], pts[2], tol) < 0)
		return -1;
	    continue;
	}

	if (bg_fit_plane(&center, &normal, npts, pts) < 0)
	    return -1;
	if (MAGNITUDE(normal) <= SMALL_FASTF)
	    return -1;
	VUNITIZE(normal);
	VMOVE(planes[f], normal);
	planes[f][W] = VDOT(normal, center);
    }

    return 0;
}


static int
arb_calc_points_quiet(struct rt_arb_internal *arb, int cgtype, const plane_t planes[6], const struct bn_tol *tol)
{
    point_t pt[8];

    for (int i = 0; i < 8; i++) {
	if (rt_arb_3face_intersect(pt[i], planes, cgtype, i*3) < 0)
	    return -1;

	for (int j = 0; j < 3; j++) {
	    int pidx = rt_arb_planes[cgtype - ARB4][i*3 + j];
	    if (!NEAR_ZERO(DIST_PNT_PLANE(pt[i], planes[pidx]), tol->dist * 100.0))
		return -1;
	}
    }

    for (int i = 0; i < 8; i++)
	VMOVE(arb->pt[i], pt[i]);

    if (rt_arb_check_points(arb, cgtype, tol) < 0)
	return -1;

    return 0;
}


static void
arb_candidate_unique_points(point_t unique_pts[8], int *num_unique, const struct rt_arb_internal *arb, fastf_t tol_sq)
{
    int equiv_pts[8];

    *num_unique = 0;
    arb_build_equiv_pts(arb, tol_sq, equiv_pts);
    for (int i = 0; i < 8; i++) {
	if (equiv_pts[i] == i) {
	    VMOVE(unique_pts[*num_unique], arb->pt[i]);
	    (*num_unique)++;
	}
    }
}


static int
arb_snap_candidate(struct rt_arb_internal *snapped, const struct rt_arb_internal *candidate,
		   int cgtype,
		   fastf_t source_volume, fastf_t source_span, const struct bn_tol *tol,
		   fastf_t *score)
{
    plane_t planes[6];
    point_t snapped_unique[8];
    fastf_t snapped_volume = 0.0;
    fastf_t max_move = 0.0;
    fastf_t max_allowed_move;
    fastf_t rel_volume_delta;
    int num_snapped_unique = 0;
    int issues = 0;

    if (arb_fit_candidate_planes(planes, candidate, cgtype, tol) < 0)
	return -1;

    memcpy(snapped, candidate, sizeof(struct rt_arb_internal));
    if (arb_calc_points_quiet(snapped, cgtype, (const plane_t *)planes, tol) < 0)
	return -1;

    (void)rt_arb_validate(NULL, snapped, tol, &issues);
    if (issues)
	return -1;

    /* The candidate already accounts for the permutation and repeated
     * slots of an ARB4 through ARB7.  Only fitting the planes and moving
     * their intersections should consume the displacement allowance. */
    for (int i = 0; i < 8; i++) {
	fastf_t move = DIST_PNT_PNT(snapped->pt[i], candidate->pt[i]);
	if (move > max_move)
	    max_move = move;
    }

    max_allowed_move = source_span * 0.05;
    if (tol->dist * 100.0 > max_allowed_move)
	max_allowed_move = tol->dist * 100.0;
    if (max_move > max_allowed_move)
	return -1;

    arb_candidate_unique_points(snapped_unique, &num_snapped_unique, snapped, tol->dist_sq);
    if (arb_hull_volume_points(&snapped_volume, (const point_t *)snapped_unique, num_snapped_unique, tol->dist_sq) < 0)
	return -1;

    rel_volume_delta = fabs(snapped_volume - source_volume) / source_volume;
    if (rel_volume_delta > 0.02)
	return -1;

    *score = max_move + rel_volume_delta * source_span;
    return 0;
}


static int
arb_try_snap_permutations(struct rt_arb_internal *best_arb, fastf_t *best_score,
			  const point_t src[8], int nsrc,
			  fastf_t source_volume, fastf_t source_span, const struct bn_tol *tol,
			  int depth, int used[8], int perm[8])
{
    int found = 0;

    if (depth == nsrc) {
	struct rt_arb_internal candidate;
	struct rt_arb_internal snapped;
	fastf_t score = INFINITY;

	arb_make_candidate(&candidate, src, nsrc, perm);
	if (arb_snap_candidate(&snapped, &candidate, nsrc, source_volume, source_span, tol, &score) == 0) {
	    if (score < *best_score) {
		memcpy(best_arb, &snapped, sizeof(struct rt_arb_internal));
		*best_score = score;
	    }
	    return 1;
	}
	return 0;
    }

    for (int i = 0; i < nsrc; i++) {
	if (used[i])
	    continue;
	used[i] = 1;
	perm[depth] = i;
	if (arb_try_snap_permutations(best_arb, best_score, src, nsrc,
				      source_volume, source_span, tol, depth + 1, used, perm))
	    found = 1;
	used[i] = 0;
    }

    return found;
}


static int
arb_try_snap_points(struct rt_arb_internal *out_arb, const point_t src[8], int nsrc,
		    fastf_t source_volume,
		    fastf_t source_span, const struct bn_tol *tol)
{
    int used[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    int perm[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    fastf_t best_score = INFINITY;

    if (nsrc < 4 || nsrc > 8)
	return -1;

    if (!arb_try_snap_permutations(out_arb, &best_score, src, nsrc,
				   source_volume, source_span, tol, 0, used, perm))
	return -1;

    return nsrc;
}


static int
arb_collect_hull_points(point_t hull_pts[8], const point_t src[8], int nsrc, fastf_t tol_sq)
{
    int *faces = NULL;
    int num_faces = 0;
    point_t *verts = NULL;
    int num_verts = 0;
    int nhull = 0;
    int dim;

    dim = bg_3d_chull(&faces, &num_faces, &verts, &num_verts, (const point_t *)src, nsrc);
    if (dim < 3 || !verts || num_verts < 4 || num_verts > 8) {
	bu_free(faces, "arb repair hull faces");
	bu_free(verts, "arb repair hull verts");
	return -1;
    }

    for (int i = 0; i < num_verts; i++) {
	int dup = 0;
	for (int j = 0; j < nhull; j++) {
	    vect_t diff;
	    VSUB2(diff, hull_pts[j], verts[i]);
	    if (MAGSQ(diff) < tol_sq) {
		dup = 1;
		break;
	    }
	}
	if (!dup) {
	    VMOVE(hull_pts[nhull], verts[i]);
	    nhull++;
	}
    }

    bu_free(faces, "arb repair hull faces");
    bu_free(verts, "arb repair hull verts");

    return nhull;
}


int
rt_arb_repair(struct rt_arb_internal *out_arb, const struct rt_arb_internal *arb, const struct bn_tol *tol, int flags)
{
    static const struct bn_tol default_tol = BN_TOL_INIT_TOL;
    point_t unique_pts[8];
    point_t hull_pts[8];
    fastf_t source_volume = 0.0;
    fastf_t source_span = 0.0;
    int issues = 0;
    int nsrc;
    int unique_count;
    int repaired_type;

    if (!out_arb || !arb)
	return -1;

    RT_ARB_CK_MAGIC(arb);

    if (!tol)
	tol = &default_tol;
    BN_CK_TOL(tol);

    (void)rt_arb_validate(NULL, arb, tol, &issues);
    if (!issues) {
	memcpy(out_arb, arb, sizeof(struct rt_arb_internal));
	return 0;
    }
    if (issues & RT_ARB_VALIDATE_NONFINITE)
	return -1;

    nsrc = arb_collect_unique_points(arb, tol->dist_sq, unique_pts);
    unique_count = nsrc;
    repaired_type = arb_try_repair_points(out_arb, (const point_t *)unique_pts, nsrc, arb, tol);
    if (repaired_type > 0)
	return repaired_type;

    if (flags & RT_ARB_REPAIR_SNAP_VERTICES) {
	source_span = arb_point_span((const point_t *)unique_pts, unique_count);
	if (source_span > tol->dist && arb_hull_volume_points(&source_volume, (const point_t *)unique_pts, unique_count, tol->dist_sq) == 0) {
	    repaired_type = arb_try_snap_points(out_arb, (const point_t *)unique_pts, nsrc,
						source_volume, source_span, tol);
	    if (repaired_type > 0)
		return repaired_type;
	}
    }

    if (!(flags & RT_ARB_REPAIR_USE_HULL))
	return -1;

    nsrc = arb_collect_hull_points(hull_pts, (const point_t *)unique_pts, nsrc, tol->dist_sq);
    repaired_type = arb_try_repair_points(out_arb, (const point_t *)hull_pts, nsrc, arb, tol);
    if (repaired_type > 0)
	return repaired_type;

    if (flags & RT_ARB_REPAIR_SNAP_VERTICES) {
	if (source_volume <= 0.0 && arb_hull_volume_points(&source_volume, (const point_t *)unique_pts, unique_count, tol->dist_sq) < 0)
	    return -1;
	if (source_span <= 0.0)
	    source_span = arb_point_span((const point_t *)unique_pts, unique_count);
	repaired_type = arb_try_snap_points(out_arb, (const point_t *)hull_pts, nsrc,
					    source_volume, source_span, tol);
	if (repaired_type > 0)
	    return repaired_type;
    }

    return -1;
}


static fastf_t
arb_face_cycles_volume6(const struct rt_arb_internal *aip,
			const struct prep_arb *pap)
{
    fastf_t volume6 = 0.0;

    /* The canonical ARB face cycles form a consistently oriented closed
     * shell, but a reflection can reverse all of them.  Use a translated
     * divergence-theorem sum to determine their global orientation.  A
     * signed triangle fan remains valid for a simple concave polygon. */
    for (int i = 0; i < pap->pa_faces; i++) {
	vect_t first;
	VSUB2(first, aip->pt[pap->pa_pindex[0][i]], pap->pa_center);
	for (int j = 1; j < pap->pa_npts[i] - 1; j++) {
	    vect_t second, third, cross;
	    VSUB2(second, aip->pt[pap->pa_pindex[j][i]], pap->pa_center);
	    VSUB2(third, aip->pt[pap->pa_pindex[j + 1][i]], pap->pa_center);
	    VCROSS(cross, second, third);
	    volume6 += VDOT(first, cross);
	}
    }

    return volume6;
}


static int
arb8_planes_from_prep(plane_t planes[6], const struct prep_arb *pa)
{
    if (pa->pa_faces != 6)
	return 0;

    for (int i = 0; i < 6; ++i) {
	if (pa->pa_npts[i] != 4)
	    return 0;
	HMOVE(planes[i], pa->pa_face[i].peqn);
    }
    return 1;
}


int
_rt_arb8_brep_planes(plane_t planes[6], struct rt_arb_internal *arb,
	const struct bn_tol *tol)
{
    struct prep_arb pa;
    pa.pa_doopt = 0;
    pa.pa_tol_sq = tol->dist_sq;
    return rt_arb_mk_planes(&pa, arb, "(brep)") >= 0 &&
	arb8_planes_from_prep(planes, &pa);
}


/* Ray prep accepts a fourth corner slightly off the plane defined by
 * the other three.  Keep the B-Rep vertex on the actual ray planes.
 * Prep collapses repeated vertices and skips degenerate faces, so its
 * face order need not match the tables for rt_arb_3face_intersect. */
static int
arb_brep_corners(struct rt_arb_internal *result,
	const struct rt_arb_internal *arb, const struct prep_arb *pa,
	const struct bn_tol *tol)
{
    /* Leave planar inputs untouched.  Allow for rounding in the
     * normalized cross product and the plane distance calculation. */
    const double roundoff_factor = 64.0 * DBL_EPSILON;
    double scale = 1.0;
    for (int i = 0; i < 8; ++i)
	V_MAX(scale, MAGNITUDE(arb->pt[i]));
    const double roundoff = scale * roundoff_factor;
    int incident[8][6] = {{0}};
    int warped = 0;
    for (int j = 0; j < pa->pa_faces; ++j) {
	for (int k = 0; k < pa->pa_npts[j]; ++k) {
	    const int i = pa->pa_pindex[k][j];
	    incident[i][j] = 1;
	    if (fabs(DIST_PNT_PLANE(arb->pt[i], pa->pa_face[j].peqn)) > roundoff)
		warped = 1;
	}
    }
    if (!warped)
	return 0;

    int equiv[8];
    arb_build_equiv_pts(arb, pa->pa_tol_sq, equiv);
    int type = 0;
    *result = *arb;
    for (int i = 0; i < 8; ++i) {
	if (equiv[i] != i) {
	    VMOVE(result->pt[i], result->pt[equiv[i]]);
	    continue;
	}
	++type;
	const fastf_t *planes[3];
	int n = 0;
	for (int j = 0; j < pa->pa_faces && n < 3; ++j)
	    if (incident[i][j])
		planes[n++] = pa->pa_face[j].peqn;
	if (n < 3 || bg_make_pnt_3planes(result->pt[i], planes[0], planes[1], planes[2]) < 0)
	    return 0;

	/* Keep coordinates fixed by an incident plane. A determinant
	 * quotient can offset even an axis-aligned face by a few ulps
	 * and leave a thin sheet over a flush opening. */
	for (int j = 0; j < n; ++j) {
	    for (int axis = X; axis <= Z; ++axis) {
		if (ZERO(planes[j][(axis + 1) % 3]) && ZERO(planes[j][(axis + 2) % 3]) &&
		    ZERO(DIST_PNT_PLANE(arb->pt[i], planes[j])))
		    result->pt[i][axis] = arb->pt[i][axis];
	    }
	}

	/* Prep defines the solid by its planes.  Small offsets on two
	 * or more faces can put their intersection more than one distance
	 * tolerance from the stored corner.  In that case require each
	 * offset to be in tolerance and leave at least half the original
	 * clearance to every opposite face.  This bounds amplification
	 * at nearly dependent planes without rejecting an oblique corner. */
	const double motion = DIST_PNT_PNT(result->pt[i], arb->pt[i]);
	if (!isfinite(motion))
	    return 0;
	for (int j = 0; j < pa->pa_faces; ++j) {
	    const fastf_t *plane = pa->pa_face[j].peqn;
	    if (motion > tol->dist) {
		const double original = DIST_PNT_PLANE(arb->pt[i], plane);
		if (incident[i][j] ? fabs(original) > tol->dist : -original <= 2.0 * motion)
		    return 0;
	    }
	    /* At an apex the fourth incident plane must agree too. */
	    const double dist = DIST_PNT_PLANE(result->pt[i], plane);
	    if (dist > roundoff || (incident[i][j] && dist < -roundoff))
		return 0;
	}
    }
    return rt_arb_check_points(result, type, tol) >= 0;
}


/**
 * "Tessellate" an ARB into an NMG data structure.  Purely a
 * mechanical transformation of one faceted object into another.
 *
 * Returns -
 * -1 failure
 * 0 OK.  *r points to nmgregion that holds this tessellation.
 */
C_DECL int
rt_arb_tess(struct nmgregion **r, struct model *m, struct rt_db_internal *ip, const struct bg_tess_tol *UNUSED(ttol), const struct bn_tol *tol)
{
    return _rt_arb_tess(r, m, ip, tol, 0);
}


int
_rt_arb_tess(struct nmgregion **r, struct model *m, struct rt_db_internal *ip, const struct bn_tol *tol, int for_brep)
{
    struct rt_arb_internal *aip;
    struct shell *s;
    struct prep_arb pa;
    register int i;
    struct faceuse *fu[6];
    struct vertex *verts[8];
    struct vertex **vertp[4];
    struct bu_list *vlfree = &rt_vlfree;
    int concave = 0;
    int reverse_concave_winding = 0;

    RT_CK_DB_INTERNAL(ip);
    aip = (struct rt_arb_internal *)ip->idb_ptr;
    RT_ARB_CK_MAGIC(aip);

    /* Non-canonical encoding fallback: when the ARB has duplicate vertex
     * pairs at unexpected positions the normal rt_arb_info face table
     * produces non-planar quads.  Build the convex hull of the unique
     * vertices and tessellate that instead. */
    if (rt_arb_nonstandard_encoding(aip, tol->dist_sq)) {
	int *hull_faces = NULL;
	int  hull_nf   = 0;
	point_t *hull_verts = NULL;
	int  hull_nv   = 0;
	int  rc;

	rc = arb_chull_compute(aip, tol->dist_sq,
			       &hull_faces, &hull_nf,
			       &hull_verts, &hull_nv);
	if (rc == 0) {
	    struct vertex **hvp;
	    struct vertex ***hvpp;
	    struct faceuse **hfu;
	    int fi;

	    hvp  = (struct vertex **)bu_calloc(hull_nv, sizeof(struct vertex *),
					       "arb chull verts nmg");
	    hvpp = (struct vertex ***)bu_calloc(3, sizeof(struct vertex **),
					       "arb chull vertp");
	    hfu  = (struct faceuse **)bu_calloc(hull_nf, sizeof(struct faceuse *),
					       "arb chull fu");

	    *r = nmg_mrsv(m);
	    s  = BU_LIST_FIRST(shell, &(*r)->s_hd);

	    for (fi = 0; fi < hull_nf; fi++) {
		hvpp[0] = &hvp[hull_faces[3*fi+0]];
		hvpp[1] = &hvp[hull_faces[3*fi+1]];
		hvpp[2] = &hvp[hull_faces[3*fi+2]];
		hfu[fi] = nmg_cmface(s, hvpp, 3);
	    }

	    for (i = 0; i < hull_nv; i++)
		if (hvp[i])
		    nmg_vertex_gv(hvp[i], hull_verts[i]);

	    for (fi = 0; fi < hull_nf; fi++)
		if (hfu[fi])
		    (void)nmg_fu_planeeqn(hfu[fi], tol);

	    nmg_fix_normals(s, vlfree, tol);
	    (void)nmg_mark_edges_real(&s->l.magic, vlfree);
	    nmg_region_a(*r, tol);

	    bu_free(hvp,  "arb chull verts nmg");
	    bu_free(hvpp, "arb chull vertp");
	    bu_free(hfu,  "arb chull fu");
	    bu_free(hull_faces, "arb chull faces");
	    bu_free(hull_verts, "arb chull verts");
	    return 0;
	}
	/* Hull failed — fall through to standard path (best effort) */
	bu_free(hull_faces, "arb chull faces");
	bu_free(hull_verts, "arb chull verts");
    }

    memset((char *)&pa, 0, sizeof(pa));
    pa.pa_doopt = 0;		/* no UV stuff */
    pa.pa_tol_sq = tol->dist_sq;
    if (rt_arb_mk_planes(&pa, aip, "(tess)") < 0) return -2;
    {
	int validation_issues = 0;
	(void)rt_arb_validate(NULL, aip, tol, &validation_issues);
	concave = validation_issues == RT_ARB_VALIDATE_CONCAVE;
	if (concave)
	    reverse_concave_winding = arb_face_cycles_volume6(aip, &pa) < 0.0;
    }

    for (i = 0; i < 8; i++)
	verts[i] = (struct vertex *)0;

    *r = nmg_mrsv(m);	/* Make region, empty shell, vertex */
    s = BU_LIST_FIRST(shell, &(*r)->s_hd);

    /* Process each face */
    for (i = 0; i < pa.pa_faces; i++) {
	if ((concave && !reverse_concave_winding) ||
	    (!concave && pa.pa_clockwise[i] != 0)) {
	    /* Counter-Clockwise orientation (CCW) */
	    vertp[0] = &verts[pa.pa_pindex[0][i]];
	    vertp[1] = &verts[pa.pa_pindex[1][i]];
	    vertp[2] = &verts[pa.pa_pindex[2][i]];
	    if (pa.pa_npts[i] > 3) {
		vertp[3] = &verts[pa.pa_pindex[3][i]];
	    }
	} else {
	    register struct vertex ***vertpp = vertp;
	    /* Clockwise orientation (CW) */
	    if (pa.pa_npts[i] > 3) {
		*vertpp++ = &verts[pa.pa_pindex[3][i]];
	    }
	    *vertpp++ = &verts[pa.pa_pindex[2][i]];
	    *vertpp++ = &verts[pa.pa_pindex[1][i]];
	    *vertpp++ = &verts[pa.pa_pindex[0][i]];
	}
	if (RT_G_DEBUG & RT_DEBUG_ARB8) {
	    bu_log("face %d, npts=%d, verts %d %d %d %d\n",
		   i, pa.pa_npts[i],
		   pa.pa_pindex[0][i], pa.pa_pindex[1][i],
		   pa.pa_pindex[2][i], pa.pa_pindex[3][i]);
	}
	if ((fu[i] = nmg_cmface(s, vertp, pa.pa_npts[i])) == 0) {
	    bu_log("rt_arb_tess(): nmg_cmface() fail on face %d\n", i);
	    return -2;
	}
    }

    struct rt_arb_internal reconstructed;
    if (for_brep && !concave && arb_brep_corners(&reconstructed, aip, &pa, tol))
	aip = &reconstructed;

    /* Associate vertex geometry */
    for (i = 0; i < 8; i++)
	if (verts[i]) nmg_vertex_gv(verts[i], aip->pt[i]);

    /* Associate face geometry.  The old three-point plane calculation is
     * safe for convex faces.  For a reflex face it can select the opposite
     * direction from the complete boundary, so use Newell's method. */
    for (i = 0; i < pa.pa_faces; i++) {
	if (concave) {
	    plane_t loop_plane;
	    struct loopuse *lu = BU_LIST_FIRST(loopuse, &fu[i]->lu_hd);
	    nmg_loop_plane_newell(lu, loop_plane);
	    if (VNEAR_ZERO(loop_plane, SMALL_FASTF))
		return -2;
	    nmg_face_g(fu[i], loop_plane);
	} else {
	    nmg_face_g(fu[i], pa.pa_face[i].peqn);
	}
    }

    /* Mark edges as real */
    (void)nmg_mark_edges_real(&s->l.magic, vlfree);

    /* Compute "geometry" for region and shell */
    nmg_region_a(*r, tol);

    /* Some arbs may not be within tolerance, so triangulate faces where needed */
    nmg_make_faces_within_tol(s, vlfree, tol);

    return 0;
}


static const fastf_t rt_arb_uvw[5*3] = {
    0, 0, 0,
    1, 0, 0,
    1, 1, 0,
    0, 1, 0,
    0, 0, 0
};


static const int rt_arb_vert_index_scramble[4] = { 0, 1, 3, 2 };


/**
 * "Tessellate" an ARB into a trimmed-NURB-NMG data structure.  Purely
 * a mechanical transformation of one faceted object into another.
 *
 * Depending on the application, it might be beneficial to keep ARBs
 * as planar-NMG objects; there is no real benefit to using B-splines
 * here, other than uniformity of the conversion for all solids.
 *
 * Returns -
 * -1 failure
 * 0 OK.  *r points to nmgregion that holds this tessellation.
 */
C_DECL int
rt_arb_tnurb(struct nmgregion **r, struct model *m, struct rt_db_internal *ip, const struct bn_tol *tol)
{
    struct rt_arb_internal *aip;
    struct shell *s;
    struct prep_arb pa;
    register int i;
    struct faceuse *fu[6];
    struct vertex *verts[8];
    struct vertex **vertp[4];
    struct edgeuse *eu;
    struct loopuse *lu;
    struct bu_list *vlfree = &rt_vlfree;

    RT_CK_DB_INTERNAL(ip);
    aip = (struct rt_arb_internal *)ip->idb_ptr;
    RT_ARB_CK_MAGIC(aip);

    memset((char *)&pa, 0, sizeof(pa));
    pa.pa_doopt = 0;		/* no UV stuff */
    pa.pa_tol_sq = tol->dist_sq;
    if (rt_arb_mk_planes(&pa, aip, "(tnurb)") < 0) return -2;

    for (i = 0; i < 8; i++)
	verts[i] = (struct vertex *)0;

    *r = nmg_mrsv(m);	/* Make region, empty shell, vertex */
    s = BU_LIST_FIRST(shell, &(*r)->s_hd);

    /* Process each face */
    for (i = 0; i < pa.pa_faces; i++) {
	if (pa.pa_clockwise[i] != 0) {
	    /* Counter-Clockwise orientation (CCW) */
	    vertp[0] = &verts[pa.pa_pindex[0][i]];
	    vertp[1] = &verts[pa.pa_pindex[1][i]];
	    vertp[2] = &verts[pa.pa_pindex[2][i]];
	    if (pa.pa_npts[i] > 3) {
		vertp[3] = &verts[pa.pa_pindex[3][i]];
	    }
	} else {
	    register struct vertex ***vertpp = vertp;
	    /* Clockwise orientation (CW) */
	    if (pa.pa_npts[i] > 3) {
		*vertpp++ = &verts[pa.pa_pindex[3][i]];
	    }
	    *vertpp++ = &verts[pa.pa_pindex[2][i]];
	    *vertpp++ = &verts[pa.pa_pindex[1][i]];
	    *vertpp++ = &verts[pa.pa_pindex[0][i]];
	}
	if (RT_G_DEBUG & RT_DEBUG_ARB8) {
	    bu_log("face %d, npts=%d, verts %d %d %d %d\n",
		   i, pa.pa_npts[i],
		   pa.pa_pindex[0][i], pa.pa_pindex[1][i],
		   pa.pa_pindex[2][i], pa.pa_pindex[3][i]);
	}
	/* The edges created will be linear, in parameter space...,
	 * but need to have edge_g_cnurb geometry. */
	if ((fu[i] = nmg_cmface(s, vertp, pa.pa_npts[i])) == 0) {
	    bu_log("rt_arb_tnurb(): nmg_cmface() fail on face %d\n", i);
	    continue;
	}
	/* March around the fu's loop assigning uv parameter values */
	lu = BU_LIST_FIRST(loopuse, &fu[i]->lu_hd);
	NMG_CK_LOOPUSE(lu);
	eu = BU_LIST_FIRST(edgeuse, &lu->down_hd);
	NMG_CK_EDGEUSE(eu);

	/* Loop always has Counter-Clockwise orientation (CCW) */
	nmg_vertexuse_a_cnurb(eu->vu_p, &rt_arb_uvw[0*3]);
	nmg_vertexuse_a_cnurb(eu->eumate_p->vu_p, &rt_arb_uvw[1*3]);
	eu = BU_LIST_NEXT(edgeuse, &eu->l);

	nmg_vertexuse_a_cnurb(eu->vu_p, &rt_arb_uvw[1*3]);
	nmg_vertexuse_a_cnurb(eu->eumate_p->vu_p, &rt_arb_uvw[2*3]);
	eu = BU_LIST_NEXT(edgeuse, &eu->l);

	nmg_vertexuse_a_cnurb(eu->vu_p, &rt_arb_uvw[2*3]);
	if (pa.pa_npts[i] > 3) {
	    nmg_vertexuse_a_cnurb(eu->eumate_p->vu_p, &rt_arb_uvw[3*3]);

	    eu = BU_LIST_NEXT(edgeuse, &eu->l);
	    nmg_vertexuse_a_cnurb(eu->vu_p, &rt_arb_uvw[3*3]);
	}
	/* Final eu must end back at the beginning */
	nmg_vertexuse_a_cnurb(eu->eumate_p->vu_p, &rt_arb_uvw[0*3]);
    }

    /* Associate vertex geometry */
    for (i = 0; i < 8; i++)
	if (verts[i]) nmg_vertex_gv(verts[i], aip->pt[i]);

    /* Associate face geometry */
    for (i = 0; i < pa.pa_faces; i++) {
	struct face_g_snurb *fg;
	int j;

	/* Let the library allocate all the storage */
	nmg_face_g_snurb(fu[i],
			 2, 2,		/* u, v order */
			 4, 4,		/* Number of knots, u, v */
			 NULL, NULL,	/* initial u, v knot vectors */
			 2, 2,		/* n_rows, n_cols */
			 RT_NURB_MAKE_PT_TYPE(3, RT_NURB_PT_XYZ, RT_NURB_PT_NONRAT),
			 NULL);		/* initial mesh */

	fg = fu[i]->f_p->g.snurb_p;
	NMG_CK_FACE_G_SNURB(fg);

	/* Assign surface knot vectors as 0, 0, 1, 1 */
	fg->u.knots[0] = fg->u.knots[1] = 0;
	fg->u.knots[2] = fg->u.knots[3] = 1;
	fg->v.knots[0] = fg->v.knots[1] = 0;
	fg->v.knots[2] = fg->v.knots[3] = 1;

	/* Assign surface control points from the corners */
	lu = BU_LIST_FIRST(loopuse, &fu[i]->lu_hd);
	NMG_CK_LOOPUSE(lu);
	eu = BU_LIST_FIRST(edgeuse, &lu->down_hd);
	NMG_CK_EDGEUSE(eu);

	/* For ctl_points, need 4 verts in order 0, 1, 3, 2 */
	for (j = 0; j < pa.pa_npts[i]; j++) {
	    VMOVE(&fg->ctl_points[rt_arb_vert_index_scramble[j]*3],
		  eu->vu_p->v_p->vg_p->coord);

	    /* Also associate edge geometry (trimming curve) */
	    nmg_edge_g_cnurb_plinear(eu);
	    eu = BU_LIST_NEXT(edgeuse, &eu->l);
	}
	if (pa.pa_npts[i] == 3) {
	    vect_t c_b;
	    /* Trimming curve describes a triangle ABC on face,
	     * generate a phantom fourth corner at A + (C-B)
	     * [3] = [0] + [2] - [1]
	     */
	    VSUB2(c_b,
		  &fg->ctl_points[rt_arb_vert_index_scramble[2]*3],
		  &fg->ctl_points[rt_arb_vert_index_scramble[1]*3]);
	    VADD2(&fg->ctl_points[rt_arb_vert_index_scramble[3]*3],
		  &fg->ctl_points[rt_arb_vert_index_scramble[0]*3],
		  c_b);
	}
    }


    /* Mark edges as real */
    (void)nmg_mark_edges_real(&s->l.magic, vlfree);

    /* Compute "geometry" for region and shell */
    nmg_region_a(*r, tol);
    return 0;
}


/* --- General ARB8 utility routines --- */

int
rt_arb_calc_points(struct rt_arb_internal *arb, int cgtype, const plane_t planes[6], const struct bn_tol *tol)
{
    int i;
    struct rt_arb_internal candidate;

    RT_ARB_CK_MAGIC(arb);
    candidate = *arb;

    /* find new points for entire solid */
    for (i = 0; i < 8; i++) {
	if (rt_arb_3face_intersect(candidate.pt[i], planes, cgtype, i*3) < 0) {
	    bu_log("rt_arb_calc_points: Intersection of planes fails %d\n", i);
	    return -1;			/* FAIL */
	}
    }

    if (rt_arb_check_points(&candidate, cgtype, tol) < 0)
	return -1;

    memcpy(arb->pt, candidate.pt, sizeof(arb->pt));
    return 0;					/* success */
}


int
rt_arb_check_points(struct rt_arb_internal *arb, int cgtype, const struct bn_tol *tol)
{
    register int i;
    const short arb8_evm[12][2] = arb8_edge_vertex_mapping;
    const short arb7_evm[12][2] = arb7_edge_vertex_mapping;
    const short arb5_evm[9][2] = arb5_edge_vertex_mapping;

    switch (cgtype) {
	case ARB8:
	    for (i = 0; i < 12; ++i) {
		if (VNEAR_EQUAL(arb->pt[arb8_evm[i][0]],
				arb->pt[arb8_evm[i][1]],
				tol->dist))
		    return -1;
	    }
	    break;
	case ARB7:
	    for (i = 0; i < 11; ++i) {
		if (VNEAR_EQUAL(arb->pt[arb7_evm[i][0]],
				arb->pt[arb7_evm[i][1]],
				tol->dist))
		    return -1;
	    }
	    break;
	case ARB6:
	    for (i = 0; i < 8; ++i) {
		if (VNEAR_EQUAL(arb->pt[local_arb6_edge_vertex_mapping[i][0]],
				arb->pt[local_arb6_edge_vertex_mapping[i][1]],
				tol->dist))
		    return -1;
	    }
	    break;
	case ARB5:
	    for (i = 0; i < 8; ++i) {
		if (VNEAR_EQUAL(arb->pt[arb5_evm[i][0]],
				arb->pt[arb5_evm[i][1]],
				tol->dist))
		    return -1;
	    }
	    break;
	case ARB4:
	    for (i = 0; i < 6; ++i) {
		if (VNEAR_EQUAL(arb->pt[local_arb4_edge_vertex_mapping[i][0]],
				arb->pt[local_arb4_edge_vertex_mapping[i][1]],
				tol->dist))
		    return -1;
	    }
	    break;
    }

    return 0;
}


int
rt_arb_3face_intersect(
    point_t point,
    const plane_t planes[6], /* assumes [6] planes */
    int type,		/* 4..8 */
    int loc)
{
    int j;
    int i1, i2, i3;
    int ret;

    j = type - ARB4;
    if (j < 0 || j > 4 || loc < 0 || loc + 2 >= 24)
	return -1;

    i1 = rt_arb_planes[j][loc];
    i2 = rt_arb_planes[j][loc+1];
    i3 = rt_arb_planes[j][loc+2];

    if (i1 < 0 || i1 >= 6 || i2 < 0 || i2 >= 6 || i3 < 0 || i3 >= 6)
	return -1;

    ret = bg_make_pnt_3planes(point, planes[i1], planes[i2], planes[i3]);
    if (ret < 0)
	return ret;

    if (!isfinite(point[X]) || !isfinite(point[Y]) || !isfinite(point[Z]))
	return -1;

    return 0;
}


int
rt_arb_calc_planes(struct bu_vls *error_msg_ret,
		   struct rt_arb_internal *arb,
		   int cgtype,
		   plane_t planes[6],
		   const struct bn_tol *tol)
{
    const int arb_faces[5][24] = rt_arb_faces;
    plane_t candidate[6];

    /* ARB4 at location 0, ARB5 at 1, etc. */
    int type = cgtype - ARB4;
    if (type < 0 || type > 4)
	return -1;

    RT_ARB_CK_MAGIC(arb);
    BN_CK_TOL(tol);
    memcpy(candidate, planes, sizeof(candidate));

    for (int i = 0; i < 6; i++) {
	if (arb_faces[type][i*4] == -1)
	    break;	/* faces are done */

	int p1 = arb_faces[type][i*4];
	int p2 = arb_faces[type][i*4+1];
	int p3 = arb_faces[type][i*4+2];

	if (bg_make_plane_3pnts(candidate[i],
			     arb->pt[p1],
			     arb->pt[p2],
			     arb->pt[p3],
			     tol) < 0) {
	    bu_vls_printf(error_msg_ret, "%d %d%d%d%d (bad face)\n",
			  i+1, p1+1, p2+1, p3+1, arb_faces[type][i*4+3]+1);
	    return -1;
	}
    }

    memcpy(planes, candidate, sizeof(candidate));
    return 0;
}


C_DECL int
rt_arb_params(struct pc_pc_set * UNUSED(ps), const struct rt_db_internal *ip)
{
    RT_CK_DB_INTERNAL(ip);

    return 0;			/* OK */
}


/**
 * compute surface area of an arb8 by dividing it into
 * it's component faces and summing the face areas.
 */
C_DECL void
rt_arb_surf_area(fastf_t *area, const struct rt_db_internal *ip)
{
    struct rt_arb_internal *arb = (struct rt_arb_internal *)ip->idb_ptr;
    RT_ARB_CK_MAGIC(arb);

    *area = 0.0;

    /* set up tolerance */
    struct bn_tol tol;
    tol.magic = BN_TOL_MAGIC;
    tol.dist = 0.0001; /* to get old behavior of rt_arb_std_type() */
    tol.dist_sq = tol.dist * tol.dist;
    tol.perp = 1e-5;
    tol.para = 1 - tol.perp;

    /* Non-canonical encoding: use convex hull triangle areas */
    if (rt_arb_nonstandard_encoding(arb, tol.dist_sq)) {
	int *hull_faces = NULL;
	int  hull_nf   = 0;
	point_t *hull_verts = NULL;
	int  hull_nv   = 0;

	if (arb_chull_compute(arb, tol.dist_sq,
			      &hull_faces, &hull_nf,
			      &hull_verts, &hull_nv) == 0) {
	    fastf_t tot = 0.0;
	    int fi;
	    for (fi = 0; fi < hull_nf; fi++) {
		vect_t e1, e2, cross;
		VSUB2(e1, hull_verts[hull_faces[3*fi+1]], hull_verts[hull_faces[3*fi+0]]);
		VSUB2(e2, hull_verts[hull_faces[3*fi+2]], hull_verts[hull_faces[3*fi+0]]);
		VCROSS(cross, e1, e2);
		tot += 0.5 * MAGNITUDE(cross);
	    }
	    *area += tot;
	    bu_free(hull_faces, "arb chull faces");
	    bu_free(hull_verts, "arb chull verts");
	    return;
	}
	bu_free(hull_faces, "arb chull faces");
	bu_free(hull_verts, "arb chull verts");
	/* fall through to standard path on failure */
    }

    int cgtype, type;
    /* find the specific arb type, in GIFT order. */
    if ((cgtype = rt_arb_std_type(ip, &tol)) == 0)
	return;

    type = cgtype - 4;

    /* Build equiv_pts[] so that coincident vertices are mapped to the
     * lowest-numbered equivalent vertex.  This handles non-canonical ARB
     * encodings where the coincident pairs are not at the positions assumed
     * by rt_arb_faces (e.g. an ARB6 with pt[1]==pt[2] instead of the
     * canonical pt[4]==pt[5] and pt[6]==pt[7]).  Without this, faces whose
     * three bg_make_plane_3pnts points happen to be duplicates get silently
     * skipped, giving a badly underestimated surface area. */
    int equiv_pts[8];
    fastf_t dist_sq = tol.dist * tol.dist;
    equiv_pts[0] = 0;
    for (int ei = 1; ei < 8; ei++) {
	int found = 0;
	for (int ej = ei-1; ej >= 0; ej--) {
	    vect_t work;
	    VSUB2(work, arb->pt[ei], arb->pt[ej]);
	    if (MAGSQ(work) < dist_sq) {
		equiv_pts[ei] = equiv_pts[ej];
		found = 1;
		break;
	    }
	}
	if (!found)
	    equiv_pts[ei] = ei;
    }

    fastf_t tot_area = 0.0;
    int i;
    const int arb_faces[5][24] = rt_arb_faces;
    for (i = 0; i < 6; i++) {
        int raw[4]; /* raw face vertex indices from table */
        int uniq[4]; /* deduplicated indices */
        int nuniq = 0;

        raw[0] = arb_faces[type][i*4+0];
        raw[1] = arb_faces[type][i*4+1];
        raw[2] = arb_faces[type][i*4+2];
        raw[3] = arb_faces[type][i*4+3];
        if (raw[0] == -1)
            continue;

	/* Apply equiv_pts and collect unique vertex indices for this face */
	for (int ri = 0; ri < 4; ri++) {
	    int idx;
	    int dup;
	    int ui;

	    if (raw[ri] < 0)
		continue;
	    idx = equiv_pts[raw[ri]];

	    /* check for duplicate */
	    dup = 0;
	    for (ui = 0; ui < nuniq; ui++) {
		if (uniq[ui] == idx) { dup = 1; break; }
	    }
	    if (!dup)
		uniq[nuniq++] = idx;
	}

	if (nuniq < 3)
	    continue; /* degenerate face - skip */

        /* validate: ensure first 3 unique points are non-collinear */
        plane_t face_plane;
        if (bg_make_plane_3pnts(face_plane, arb->pt[uniq[0]], arb->pt[uniq[1]], arb->pt[uniq[2]], &tol) < 0)
            continue;

	/* Compute face area by a triangle fan from uniq[0].
	 *
	 * The previous approach (bg_3d_polygon_sort_ccw + bg_3d_polygon_area)
	 * was buggy for faces whose vertices are symmetric about the origin:
	 * sort_ccw_3d sorts by cross-product against the origin, so when two
	 * opposite face vertices V_i and V_j satisfy VDOT(normal, V_i × V_j)
	 * == 0, they compare as "equal", producing a non-transitive ordering.
	 * A sort with such a comparator may yield a "bowtie" arrangement where
	 * the quadrilateral diagonal formula gives zero area.  Replacing the
	 * sort with a triangle fan avoids this entirely: the fan always gives
	 * the correct (unsigned) area for a convex planar polygon, independent
	 * of vertex ordering relative to the origin.                         */
	fastf_t face_area = 0.0;
	for (int k = 1; k < nuniq - 1; k++) {
	    vect_t e1, e2, cross;
	    VSUB2(e1, arb->pt[uniq[k]],   arb->pt[uniq[0]]);
	    VSUB2(e2, arb->pt[uniq[k+1]], arb->pt[uniq[0]]);
	    VCROSS(cross, e1, e2);
	    face_area += 0.5 * MAGNITUDE(cross);
	}
        tot_area += face_area;
    }

    *area += fabs(tot_area);
}


/**
 * compute volume of an arb8 by dividing it into
 * 6 arb4 and summing the volumes.
 */
C_DECL void
rt_arb_volume(fastf_t *vol, const struct rt_db_internal *ip)
{
    int i, a, b, c, d;
    vect_t b_a, c_a, area;
    fastf_t arb4_height;
    plane_t plane;
    struct bn_tol tmp_tol;
    struct rt_arb_internal *aip = (struct rt_arb_internal *)ip->idb_ptr;
    RT_ARB_CK_MAGIC(aip);

    /* tol struct needed for bg_make_plane_3pnts,
     * can't be passed to the function since it
     * must fit into the rt_functab interface */
    tmp_tol.magic = BN_TOL_MAGIC;
    tmp_tol.dist = RT_LEN_TOL;
    tmp_tol.dist_sq = tmp_tol.dist * tmp_tol.dist;

    /* Non-canonical encoding: use convex hull and the divergence theorem */
    if (rt_arb_nonstandard_encoding(aip, tmp_tol.dist_sq)) {
	int *hull_faces = NULL;
	int  hull_nf   = 0;
	point_t *hull_verts = NULL;
	int  hull_nv   = 0;

	if (arb_chull_compute(aip, tmp_tol.dist_sq,
			      &hull_faces, &hull_nf,
			      &hull_verts, &hull_nv) == 0) {
	    /* Signed volume via divergence theorem:
	     *   V = (1/6) |sum_triangles  v0 . (v1 x v2)|
	     * Works for any orientation of the hull triangles. */
	    fastf_t signed_vol = 0.0;
	    int fi;
	    for (fi = 0; fi < hull_nf; fi++) {
		vect_t cross;
		VCROSS(cross,
		       hull_verts[hull_faces[3*fi+1]],
		       hull_verts[hull_faces[3*fi+2]]);
		signed_vol += VDOT(hull_verts[hull_faces[3*fi+0]], cross);
	    }
	    *vol = fabs(signed_vol) / 6.0;
	    bu_free(hull_faces, "arb chull faces");
	    bu_free(hull_verts, "arb chull verts");
	    return;
	}
	bu_free(hull_faces, "arb chull faces");
	bu_free(hull_verts, "arb chull verts");
	/* fall through to standard path on failure */
    }

    *vol = 0.0;
    for (i = 0; i < 6; i++) {
	/* a, b, c = base of the arb4 */
	a = farb4[i][0];
	b = farb4[i][1];
	c = farb4[i][2];
	/* d = "top" point of the arb4 */
	d = farb4[i][3];

	/* create a plane from a, b, c */
	if (bg_make_plane_3pnts(plane, aip->pt[a], aip->pt[b], aip->pt[c], &tmp_tol) < 0) {
	    continue;
	}

	/* height of arb4 is distance from the plane created using the
	 * points of the base, and the top point 'd' */
	arb4_height = fabs(DIST_PNT_PLANE(aip->pt[d], plane));

	/* calculate area of arb4 base */
	VSUB2(b_a, aip->pt[b], aip->pt[a]);
	VSUB2(c_a, aip->pt[c], aip->pt[a]);
	VCROSS(area, b_a, c_a);

	*vol += MAGNITUDE(area) * arb4_height;
    }
    *vol /= 6.0;
}

int
rt_arb_get_edge_list(const struct rt_db_internal *ip, const short (*edge_list[])[2])
{
    size_t edge_count = 0;
    int arb_type;
    struct bn_tol tmp_tol;
    struct rt_arb_internal *aip = (struct rt_arb_internal *)ip->idb_ptr;

    /* rt_arb_get_edge_list is returning pointers to arrays.  To avoid returning
     * a pointer to a locally scoped array, we define static arrays */
    static const short arb8_evm[12][2] = arb8_edge_vertex_mapping;
    static const short arb7_evm[12][2] = arb7_edge_vertex_mapping;
    static const short arb5_evm[9][2] = arb5_edge_vertex_mapping;
    static const short arb4_evm[5][2] = arb4_edge_vertex_mapping;

    RT_ARB_CK_MAGIC(aip);

    /* set up tolerance for rt_arb_std_type */
    tmp_tol.magic = BN_TOL_MAGIC;
    tmp_tol.dist = 0.0001; /* to get old behavior of rt_arb_std_type() */
    tmp_tol.dist_sq = tmp_tol.dist * tmp_tol.dist;
    tmp_tol.perp = 1e-5;
    tmp_tol.para = 1 - tmp_tol.perp;

    /* get number of vertices in arb_type */
    arb_type = rt_arb_std_type(ip, &tmp_tol);

    switch (arb_type) {
	case ARB8:
	    edge_count = 12;
	    (*edge_list) = arb8_evm;

	    break;
	case ARB7:
	    edge_count = 12;
	    (*edge_list) = arb7_evm;

	    break;
	case ARB6:
	    edge_count = 10;
	    (*edge_list) = local_arb6_edge_vertex_mapping;

	    break;
	case ARB5:
	    edge_count = 9;
	    (*edge_list) = arb5_evm;

	    break;
	case ARB4:
	    edge_count = 5;
	    (*edge_list) = arb4_evm;

	    break;
	default:
	    return edge_count;
    }

    return edge_count;
}


int
rt_arb_find_e_nearest_pt2(int *edge,
			  int *vert1,
			  int *vert2,
			  const struct rt_db_internal *ip,
			  const point_t pt2,
			  const mat_t mat,
			  fastf_t ptol)
{
    int i;
    fastf_t dist=MAX_FASTF, tmp_dist;
    const short (*edge_list)[2] = {0};
    int edge_count = 0;
    struct bn_tol tol;
    struct rt_arb_internal *aip = (struct rt_arb_internal *)ip->idb_ptr;

    RT_ARB_CK_MAGIC(aip);

    /* first build a list of edges */
    edge_count = rt_arb_get_edge_list(ip, &edge_list);
    if (edge_count == 0)
	return -1;

    /* build a tolerance structure for the bn_dist routine */
    tol.magic   = BN_TOL_MAGIC;
    tol.dist    = 0.0;
    tol.dist_sq = 0.0;
    tol.perp    = 0.0;
    tol.para    = 1.0;

    /* now look for the closest edge */
    for (i = 0; i < edge_count; i++) {
	point_t p1, p2, pca;
	vect_t p1_to_pca, p1_to_p2;
	int ret;

	MAT4X3PNT(p1, mat, aip->pt[edge_list[i][0]]);
	p1[Z] = 0.0;

	if (edge_list[i][0] == edge_list[i][1]) {
	    tmp_dist = bg_dist_pnt3_pnt3(pt2, p1);

	    if (tmp_dist < ptol) {
		*vert1 = edge_list[i][0] + 1;
		*vert2 = *vert1;
		*edge = i + 1;

		return 0;
	    }

	    ret = 4;
	} else {
	    MAT4X3PNT(p2, mat, aip->pt[edge_list[i][1]]);
	    p2[Z] = 0.0;
	    ret = bg_dist_pnt2_lseg2(&tmp_dist, pca, p1, p2, pt2, &tol);
	}

	if (ret < 3 || tmp_dist < dist) {
	    switch (ret) {
		case 0:
		    dist = 0.0;
		    if (tmp_dist < 0.5) {
			*vert1 = edge_list[i][0] + 1;
			*vert2 = edge_list[i][1] + 1;
		    } else {
			*vert1 = edge_list[i][1] + 1;
			*vert2 = edge_list[i][0] + 1;
		    }
		    *edge = i + 1;
		    break;
		case 1:
		    dist = 0.0;
		    *vert1 = edge_list[i][0] + 1;
		    *vert2 = edge_list[i][1] + 1;
		    *edge = i + 1;
		    break;
		case 2:
		    dist = 0.0;
		    *vert1 = edge_list[i][1] + 1;
		    *vert2 = edge_list[i][0] + 1;
		    *edge = i + 1;
		    break;
		case 3:
		    dist = tmp_dist;
		    *vert1 = edge_list[i][0] + 1;
		    *vert2 = edge_list[i][1] + 1;
		    *edge = i + 1;
		    break;
		case 4:
		    dist = tmp_dist;
		    *vert1 = edge_list[i][1] + 1;
		    *vert2 = edge_list[i][0] + 1;
		    *edge = i + 1;
		    break;
		case 5:
		    dist = tmp_dist;
		    V2SUB2(p1_to_pca, pca, p1);
		    V2SUB2(p1_to_p2, p2, p1);
		    if (MAG2SQ(p1_to_pca) / MAG2SQ(p1_to_p2) < 0.25) {
			*vert1 = edge_list[i][0] + 1;
			*vert2 = edge_list[i][1] + 1;
		    } else {
			*vert1 = edge_list[i][1] + 1;
			*vert2 = edge_list[i][0] + 1;
		    }
		    *edge = i + 1;
		    break;
	    }
	}
    }

    return 0;
}

C_DECL int
rt_arb_labels(struct rt_point_labels *pl, int pl_max, const mat_t xform, const struct rt_db_internal *ip, const struct bn_tol *utol)
{
    if (!pl || pl_max < 8 || !ip)
	return 0;

    const struct bn_tol ltol = BN_TOL_INIT_TOL;
    const struct bn_tol *tol = (utol) ? utol : &ltol;
    struct rt_arb_internal *arb= (struct rt_arb_internal *)ip->idb_ptr;
    RT_ARB_CK_MAGIC(arb);
    int es_type = rt_arb_std_type(ip, tol);

    point_t pos_view;
    int npl = 0;

#define POINT_LABEL(_pt, _char) { \
    VMOVE(pl[npl].pt, _pt); \
    pl[npl].str[0] = _char; \
    pl[npl++].str[1] = '\0'; }

    switch (es_type)
    {
	case ARB8:
	    for (int i=0; i<8; i++) {
		MAT4X3PNT(pos_view, xform, arb->pt[i]);
		POINT_LABEL(pos_view, i+'1');
	    }
	    return 8;
	case ARB7:
	    for (int i=0; i<7; i++) {
		MAT4X3PNT(pos_view, xform, arb->pt[i]);
		POINT_LABEL(pos_view, i+'1');
	    }
	    return 7;
	case ARB6:
	    for (int i=0; i<5; i++) {
		MAT4X3PNT(pos_view, xform, arb->pt[i]);
		POINT_LABEL(pos_view, i+'1');
	    }
	    MAT4X3PNT(pos_view, xform, arb->pt[6]);
	    POINT_LABEL(pos_view, '6');
	    return 6;
	case ARB5:
	    for (int i=0; i<5; i++) {
		MAT4X3PNT(pos_view, xform, arb->pt[i]);
		POINT_LABEL(pos_view, i+'1');
	    }
	    return 5;
	case ARB4:
	    for (int i=0; i<3; i++) {
		MAT4X3PNT(pos_view, xform, arb->pt[i]);
		POINT_LABEL(pos_view, i+'1');
	    }
	    MAT4X3PNT(pos_view, xform, arb->pt[4]);
	    POINT_LABEL(pos_view, '4');
	    return 4;
	default:
	    return 0;
    }
}

C_DECL int
rt_arb_perturb(struct rt_db_internal **oip, const struct rt_db_internal *ip, int UNUSED(planar_only), fastf_t val)
{
    if (NEAR_ZERO(val, SMALL_FASTF))
	return BRLCAD_OK;

    if (!oip || !ip)
	return BRLCAD_ERROR;

    struct rt_arb_internal *oarb = (struct rt_arb_internal *)ip->idb_ptr;
    RT_ARB_CK_MAGIC(oarb);

    struct bn_tol arb_tol = BN_TOL_INIT_TOL;
    arb_tol.dist = 0.0001; /* to get old behavior of rt_arb_std_type() */
    arb_tol.dist_sq = arb_tol.dist * arb_tol.dist;
    struct rt_arb_internal repaired = {0};
    struct rt_db_internal repaired_internal;
    const struct rt_db_internal *working_ip = ip;
    int validation_issues = 0;
    (void)rt_arb_validate(NULL, oarb, &arb_tol, &validation_issues);
    if (validation_issues & RT_ARB_VALIDATE_NONSTANDARD) {
	/* Plane offsetting depends on the canonical face table.  Legacy ARBs
	 * may encode the same valid volume with their duplicate vertices in a
	 * different slot pattern, so canonicalize that representation before
	 * calculating the planes. */
	if (rt_arb_repair(&repaired, oarb, &arb_tol, 0) < 0)
	    return BRLCAD_ERROR;
	oarb = &repaired;
	repaired_internal = *ip;
	repaired_internal.idb_ptr = &repaired;
	working_ip = &repaired_internal;
    }
    int arbType = rt_arb_std_type(working_ip, &arb_tol);

    // For arbs, we bump all the faces in or out.  Rather than trying to
    // update all the vertices to reflect all the planar moves without
    // rotating any of the faces, we just construct the planes and return
    // an ARBN.  This will take up to 6 planes.
    plane_t planes[6];
    struct bu_vls calc_plane_err = BU_VLS_INIT_ZERO;
    if (rt_arb_calc_planes(&calc_plane_err, oarb, arbType, planes, &arb_tol) < 0) {
	bu_log("rt_arb_perturb(arb8.c:%d): %s\n", __LINE__, bu_vls_cstr(&calc_plane_err));
	bu_vls_free(&calc_plane_err);
	return BRLCAD_ERROR;
    }
    bu_vls_free(&calc_plane_err);


    const int arb_faces[5][24] = rt_arb_faces;
    int type = arbType - ARB4;  /* ARB4 is at 0, ARB5 at 1, etc. */

    // For each active plane, we:
    // 1.  Determine the closest point on the plane to the arb center.
    // 2.  Construct the scale vector based on the plane normal
    // 3.  Apply that vector to the closest point
    // 4.  Use the new point and original plane vector to define a new
    //     plane
    point_t arb_center;
    rt_arb_centroid(&arb_center, ip);
    int afaces = 0;
    for (int i = 0; i < 6; i++) {
	if (arb_faces[type][i*4] == -1)
	    continue;
	fastf_t fx, fy;
	bg_plane_closest_pt(&fx, &fy, &planes[i], &arb_center);
	point_t cp;
	bg_plane_pt_at(&cp, &planes[i], fx, fy);
	/* ARBN uses outward-facing planes with the interior on the
	 * non-positive side of each plane. */
	if (DIST_PNT_PLANE(arb_center, planes[i]) > 0.0) {
	    HREVERSE(planes[i], planes[i]);
	}
	vect_t normal;
	VMOVE(normal, planes[i]);
	VUNITIZE(normal);
	vect_t offset;
	VSCALE(offset, normal, val);
	point_t np;
	VADD2(np, cp, offset);
	plane_t nplane;
	bg_plane_pt_nrml(&nplane, np, normal);
	HMOVE(planes[i], nplane);
	afaces++;
    }

    // Make the output ARBN
    struct rt_db_internal *nip;
    BU_GET(nip, struct rt_db_internal);
    RT_DB_INTERNAL_INIT(nip);
    nip->idb_major_type = DB5_MAJORTYPE_BRLCAD;
    nip->idb_type = ID_ARBN;
    nip->idb_meth = &OBJ[ID_ARBN];
    struct rt_arbn_internal *arbn = NULL;
    BU_ALLOC(arbn, struct rt_arbn_internal);
    nip->idb_ptr = arbn;
    arbn->magic = RT_ARBN_INTERNAL_MAGIC;
    arbn->neqn = afaces;
    arbn->eqn = (plane_t *)bu_calloc(afaces, sizeof(plane_t), "arbn eqns");
    afaces = 0;
    for (int i = 0; i < 6; i++) {
	if (arb_faces[type][i*4] == -1)
	    continue;
	HMOVE(arbn->eqn[afaces], planes[i]);
	afaces++;
    }

    *oip = nip;
    return BRLCAD_OK;
}

C_DECL const char *
rt_arb_keypoint(point_t *pt, const char *keystr, const mat_t mat, const struct rt_db_internal *ip, const struct bn_tol *UNUSED(tol))
{
    if (!pt || !ip)
	return NULL;

    point_t mpt = VINIT_ZERO;
    struct rt_arb_internal *arb = (struct rt_arb_internal *)ip->idb_ptr;
    RT_ARB_CK_MAGIC(arb);

    static const char *default_keystr = "V1";
    const char *k = (keystr) ? keystr : default_keystr;
    const char *w = (keystr) ? keystr : default_keystr;

    // Allow V# style specification of vertex numbers
    if (*w == 'V') {
	const char *ptr = w + 1;
	int vertex_number = (*ptr) - '0';
	if (vertex_number < 1 || vertex_number > 8) {
	    // Overriding (TODO - this matches MGED behavior, but probably
	    // isn't really what we should be doing - this indicates an invalid
	    // V# specifier.)
	    vertex_number = 1;
	    k = default_keystr;
	}
	VMOVE(mpt, arb->pt[vertex_number-1]);
	goto arb_kpt_end;
    }

    // No keystr matches - failed
    return NULL;

arb_kpt_end:

    MAT4X3PNT(*pt, mat, mpt);

    return k;
}


/** @} */

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
