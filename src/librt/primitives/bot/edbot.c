/*                         E D B O T . C
 * BRL-CAD
 *
 * Copyright (c) 1996-2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */
/** @file primitives/edbot.c
 *
 */

#include "common.h"

#include <math.h>
#include <limits.h>
#include <string.h>

#include "bg/tri_ray.h"
#include "vmath.h"
#include "nmg.h"
#include "raytrace.h"
#include "rt/geom.h"
#include "rt/primitives/bot.h"
#include "bu/arg.h"
#include "wdb.h"

#include "../edit_private.h"

#define ECMD_BOT_PICKV		30061	/* pick a BOT vertex */
#define ECMD_BOT_PICKE		30062	/* pick a BOT edge */
#define ECMD_BOT_PICKT		30063	/* pick a BOT triangle */
#define ECMD_BOT_MOVEV		30064	/* move a BOT vertex */
#define ECMD_BOT_MOVEE		30065	/* move a BOT edge */
#define ECMD_BOT_MOVET		30066	/* move a BOT triangle */
#define ECMD_BOT_MODE		30067	/* set BOT mode */
#define ECMD_BOT_ORIENT		30068	/* set BOT face orientation */
#define ECMD_BOT_THICK		30069	/* set face thickness (one or all) */
#define ECMD_BOT_FMODE		30070	/* set face mode (one or all) */
#define ECMD_BOT_FDEL		30071	/* delete current face */
#define ECMD_BOT_FLAGS		30072	/* set BOT flags */
/*
 * Move a list of vertices by a common XYZ delta.
 *
 * e_para[0..2]            = ΔX ΔY ΔZ (local units)
 * e_para[3..3+N-1]        = N vertex indices  (N = e_inpara - 3)
 * e_inpara >= 4            (at least one vertex index)
 */
#define ECMD_BOT_MOVEV_LIST	30073
/*
 * Split a selected edge by inserting its midpoint as a new vertex and
 * replacing the two adjacent triangles with four triangles.
 * Uses bot_verts[0] (start) and bot_verts[1] (end) set by a prior
 * ECMD_BOT_PICKE; no e_para needed.
 */
#define ECMD_BOT_ESPLIT		30074
/*
 * Split a selected face into three triangles by inserting the face centroid
 * as a new vertex.
 * Uses bot_verts[0..2] set by a prior ECMD_BOT_PICKT; no e_para needed.
 */
#define ECMD_BOT_FSPLIT		30075
/*
 * Fuse duplicate vertices (within the model tolerance).
 * Calls rt_bot_vertex_fuse(); no e_para values needed.
 * Returns the number of vertices removed (logged to log_str).
 */
#define ECMD_BOT_VERTEX_FUSE	30076
/*
 * Remove duplicate faces.
 * Calls rt_bot_face_fuse(); no e_para values needed.
 * Returns the number of faces removed (logged to log_str).
 */
#define ECMD_BOT_FACE_FUSE	30077

C_DECL void *
rt_edit_bot_prim_edit_create(struct rt_edit *UNUSED(s))
{
    struct rt_bot_edit *b;
    BU_GET(b, struct rt_bot_edit);

    b->bot_verts[0] = -1;
    b->bot_verts[1] = -1;
    b->bot_verts[2] = -1;

    return (void *)b;
}

C_DECL void
rt_edit_bot_prim_edit_destroy(void *ptr)
{
    struct rt_bot_edit *b = (struct rt_bot_edit *)ptr;
    if (!b)
	return;

    b->bot_verts[0] = -1;
    b->bot_verts[1] = -1;
    b->bot_verts[2] = -1;

    BU_PUT(b, struct rt_bot_edit);
}

C_DECL void
rt_edit_bot_prim_edit_reset(struct rt_edit *s)
{
    struct rt_bot_edit *b = (struct rt_bot_edit *)s->ipe_ptr;
    b->bot_verts[0] = -1;
    b->bot_verts[1] = -1;
    b->bot_verts[2] = -1;
}

C_DECL void
rt_edit_bot_set_edit_mode(struct rt_edit *s, int mode)
{
    rt_edit_set_edflag(s, mode);

    switch (mode) {
	case ECMD_BOT_MOVEV:
	case ECMD_BOT_MOVEE:
	case ECMD_BOT_MOVET:
	case ECMD_BOT_MOVEV_LIST:
	    s->edit_mode = RT_PARAMS_EDIT_TRANS;
	    break;
	case ECMD_BOT_PICKV:
	case ECMD_BOT_PICKE:
	case ECMD_BOT_PICKT:
	    s->edit_mode = RT_PARAMS_EDIT_PICK;
	    break;
	default:
	    break;
    };

    bu_clbk_t f = NULL;
    void *d = NULL;
    int flag = 1;
    rt_edit_map_clbk_get(&f, &d, s->m, ECMD_EAXES_POS, BU_CLBK_DURING);
    if (f)
	(*f)(0, NULL, d, &flag);
}

static void
bot_ed(struct rt_edit *s, int arg, int UNUSED(a), int UNUSED(b), void *UNUSED(data))
{
    rt_edit_bot_set_edit_mode(s, arg);

    /* Calling rt_edit_process here ensures the editing axes update
     * immediately after a menu selection.  For pick/move modes waiting
     * for mouse input, ft_edit is a no-op, but the keypoint and axes
     * display still advance to the correct position. */
    rt_edit_process(s);

    bu_clbk_t f = NULL;
    void *d = NULL;
    int flag = 1;
    rt_edit_map_clbk_get(&f, &d, s->m, ECMD_EAXES_POS, BU_CLBK_DURING);
    if (f)
	(*f)(0, NULL, d, &flag);
}
struct rt_edit_menu_item bot_menu[] = {
    { "BOT MENU", NULL, 0 },
    { "Pick Vertex", bot_ed, ECMD_BOT_PICKV },
    { "Pick Edge", bot_ed, ECMD_BOT_PICKE },
    { "Pick Triangle", bot_ed, ECMD_BOT_PICKT },
    { "Move Vertex", bot_ed, ECMD_BOT_MOVEV },
    { "Move Edge", bot_ed, ECMD_BOT_MOVEE },
    { "Move Triangle", bot_ed, ECMD_BOT_MOVET },
    { "Move Vertex List", bot_ed, ECMD_BOT_MOVEV_LIST },
    { "Split Edge", bot_ed, ECMD_BOT_ESPLIT },
    { "Split Face", bot_ed, ECMD_BOT_FSPLIT },
    { "Fuse Vertices", bot_ed, ECMD_BOT_VERTEX_FUSE },
    { "Fuse Faces", bot_ed, ECMD_BOT_FACE_FUSE },
    { "Delete Triangle", bot_ed, ECMD_BOT_FDEL },
    { "Select Mode", bot_ed, ECMD_BOT_MODE },
    { "Select Orientation", bot_ed, ECMD_BOT_ORIENT },
    { "Set flags", bot_ed, ECMD_BOT_FLAGS },
    { "Set Face Thickness", bot_ed, ECMD_BOT_THICK },
    { "Set Face Mode", bot_ed, ECMD_BOT_FMODE },
    { "", NULL, 0 }
};

C_DECL struct rt_edit_menu_item *
rt_edit_bot_menu_item(const struct bn_tol *UNUSED(tol))
{
    return bot_menu;
}

static int
bot_vertex_is_valid(const struct rt_bot_internal *bot, int vertex)
{
    return bot && bot->vertices && vertex >= 0 &&
	(size_t)vertex < bot->num_vertices;
}

static int
bot_integer_param(struct rt_edit *s, int parameter, int minimum, int maximum,
	const char *name, int *value)
{
    fastf_t input = s->e_para[parameter];
    if (input < minimum || input > maximum ||
	!EQUAL(input, floor(input))) {
	bu_vls_printf(s->log_str,
		"ERROR: %s must be an integer in [%d, %d]\n",
		name, minimum, maximum);
	return BRLCAD_ERROR;
    }

    *value = (int)input;
    return BRLCAD_OK;
}

C_DECL void
rt_edit_bot_labels(
	int *num_lines,
	point_t *lines,
	struct rt_point_labels *pl,
	int UNUSED(max_pl),
	const mat_t xform,
	struct rt_edit *s,
	struct bn_tol *UNUSED(tol))
{
    struct rt_db_internal *ip = &s->es_int;
    struct rt_bot_edit *b = (struct rt_bot_edit *)s->ipe_ptr;
    point_t pos_view;
    int npl = 0;

#define POINT_LABEL_STR(_pt, _str) { \
    VMOVE(pl[npl].pt, _pt); \
    bu_strlcpy(pl[npl++].str, _str, sizeof(pl[0].str)); }

    struct rt_bot_internal *bot = (struct rt_bot_internal *)ip->idb_ptr;

    // Conditional labeling
    if (bot_vertex_is_valid(bot, b->bot_verts[2]) &&
	    bot_vertex_is_valid(bot, b->bot_verts[1]) &&
	    bot_vertex_is_valid(bot, b->bot_verts[0]))
    {

	RT_BOT_CK_MAGIC(bot);

	/* editing a face */
	point_t mid_pt;
	point_t p1, p2, p3;
	fastf_t one_third = 1.0/3.0;

	MAT4X3PNT(p1, xform, &bot->vertices[b->bot_verts[0]*3]);
	MAT4X3PNT(p2, xform, &bot->vertices[b->bot_verts[1]*3]);
	MAT4X3PNT(p3, xform, &bot->vertices[b->bot_verts[2]*3]);
	VADD3(mid_pt, p1, p2, p3);

	VSCALE(mid_pt, mid_pt, one_third);
	POINT_LABEL_STR(mid_pt, "face");

	*num_lines = 3;
	VMOVE(lines[0], mid_pt);
	VMOVE(lines[1], p1);
	VMOVE(lines[2], mid_pt);
	VMOVE(lines[3], p2);
	VMOVE(lines[4], mid_pt);
	VMOVE(lines[5], p3);

    } else if (bot_vertex_is_valid(bot, b->bot_verts[1]) &&
	bot_vertex_is_valid(bot, b->bot_verts[0])) {

	RT_BOT_CK_MAGIC(bot);

	/* editing an edge */
	point_t mid_pt;

	VBLEND2(mid_pt, 0.5, &bot->vertices[b->bot_verts[0]*3],
		0.5, &bot->vertices[b->bot_verts[1]*3]);

	MAT4X3PNT(pos_view, xform, mid_pt);
	POINT_LABEL_STR(pos_view, "edge");

    }
    if (bot_vertex_is_valid(bot, b->bot_verts[0])) {

	RT_BOT_CK_MAGIC(bot);

	/* editing something, always label the vertex (this is the keypoint) */
	MAT4X3PNT(pos_view, xform, &bot->vertices[b->bot_verts[0]*3]);
	POINT_LABEL_STR(pos_view, "pt");
    }

    pl[npl].str[0] = '\0';	/* Mark ending */

}

C_DECL const char *
rt_edit_bot_keypoint(
	point_t *pt,
	const char *keystr,
	const mat_t mat,
	struct rt_edit *s,
	const struct bn_tol *tol)
{
    struct rt_bot_edit *b = (struct rt_bot_edit *)s->ipe_ptr;
    struct rt_db_internal *ip = &s->es_int;
    const char *strp = OBJ[ip->idb_type].ft_keypoint(pt, keystr, mat, ip, tol);
    // If we're editing, use that position instead
    if (b && b->bot_verts[0] > -1) {
	point_t mpt = VINIT_ZERO;
	struct rt_bot_internal *bot = (struct rt_bot_internal *)ip->idb_ptr;
	RT_BOT_CK_MAGIC(bot);
	if (!bot_vertex_is_valid(bot, b->bot_verts[0]))
	    return strp;
	VMOVE(mpt, &bot->vertices[b->bot_verts[0]*3]);
	MAT4X3PNT(*pt, mat, mpt);
    }
    return strp;
}

int
ecmd_bot_mode(struct rt_edit *s)
{
    struct rt_bot_internal *bot = (struct rt_bot_internal *)s->es_int.idb_ptr;

    RT_BOT_CK_MAGIC(bot);
    int old_mode = bot->mode;

    if (s->e_inpara >= 1) {
	/* Descriptor path: set mode directly from e_para[0] */
	int mode;
	if (bot_integer_param(s, 0, RT_BOT_SURFACE, RT_BOT_PLATE_NOCOS,
		"BOT mode", &mode) != BRLCAD_OK) {
	    s->e_inpara = 0;
	    return BRLCAD_ERROR;
	}
	bot->mode = (unsigned char)mode;
	s->e_inpara = 0;
    } else {
	/* Interactive path: use callback */
	bu_clbk_t f = NULL;
	void *d = NULL;
	rt_edit_map_clbk_get(&f, &d, s->m, ECMD_BOT_MODE, BU_CLBK_DURING);
	if (f)
	    (*f)(0, NULL, d, s);
    }

    if (bot->mode == RT_BOT_PLATE || bot->mode == RT_BOT_PLATE_NOCOS) {
	if (old_mode != RT_BOT_PLATE && old_mode != RT_BOT_PLATE_NOCOS) {
	    /* need to create some thicknesses */
	    bot->thickness = (fastf_t *)bu_calloc(bot->num_faces, sizeof(fastf_t), "BOT thickness");
	    bot->face_mode = bu_bitv_new(bot->num_faces);
	}
    } else {
	if (old_mode == RT_BOT_PLATE || old_mode == RT_BOT_PLATE_NOCOS) {
	    /* free the per face memory */
	    bu_free((char *)bot->thickness, "BOT thickness");
	    bot->thickness = (fastf_t *)NULL;
	    bu_free((char *)bot->face_mode, "BOT face_mode");
	    bot->face_mode = (struct bu_bitv *)NULL;
	}
    }

    return BRLCAD_OK;
}

int
ecmd_bot_orient(struct rt_edit *s)
{
    struct rt_bot_internal *bot = (struct rt_bot_internal *)s->es_int.idb_ptr;
    RT_BOT_CK_MAGIC(bot);

    if (s->e_inpara >= 1) {
	/* Descriptor path: set orientation directly from e_para[0] */
	int orientation;
	if (bot_integer_param(s, 0, RT_BOT_UNORIENTED, RT_BOT_CW,
		"BOT orientation", &orientation) != BRLCAD_OK) {
	    s->e_inpara = 0;
	    return BRLCAD_ERROR;
	}
	bot->orientation = (unsigned char)orientation;
	s->e_inpara = 0;
    } else {
	/* Interactive path: use callback */
	bu_clbk_t f = NULL;
	void *d = NULL;
	rt_edit_map_clbk_get(&f, &d, s->m, ECMD_BOT_ORIENT, BU_CLBK_DURING);
	if (f)
	    (*f)(0, NULL, d, s);
    }

    return BRLCAD_OK;
}

int
ecmd_bot_thick(struct rt_edit *s)
{
    struct rt_bot_internal *bot = (struct rt_bot_internal *)s->es_int.idb_ptr;
    struct rt_bot_edit *b = (struct rt_bot_edit *)s->ipe_ptr;
    bu_clbk_t callback = NULL;
    void *callback_data = NULL;
    size_t face_no;

    RT_BOT_CK_MAGIC(bot);
    face_no = bot->num_faces;

    if (s->e_inpara != 1) {
	bu_vls_printf(s->log_str, "ERROR: one thickness value is required\n");
	s->e_inpara = 0;
	return BRLCAD_ERROR;
    }

    fastf_t thickness = s->e_para[0] * s->local2base;
    if (!isfinite(thickness) || thickness <= 0.0) {
	bu_vls_printf(s->log_str, "ERROR: face thickness must be positive\n");
	s->e_inpara = 0;
	return BRLCAD_ERROR;
    }

    rt_edit_map_clbk_get(&callback, &callback_data, s->m,
	    ECMD_BOT_THICK, BU_CLBK_DURING);
    if (callback && callback(0, NULL, callback_data, s) != BRLCAD_OK) {
	s->e_inpara = 0;
	return BRLCAD_ERROR;
    }

    if ((bot->mode != RT_BOT_PLATE && bot->mode != RT_BOT_PLATE_NOCOS) ||
	!bot->thickness) {
	bu_vls_printf(s->log_str, "ERROR: face thickness requires a plate BOT\n");
	s->e_inpara = 0;
	return BRLCAD_ERROR;
    }

    if (b->bot_verts[0] >= 0 && b->bot_verts[1] >= 0 && b->bot_verts[2] >= 0) {
	for (size_t i = 0; i < bot->num_faces; i++) {
	    if (bot->faces[3*i] == b->bot_verts[0] &&
		bot->faces[3*i+1] == b->bot_verts[1] &&
		bot->faces[3*i+2] == b->bot_verts[2]) {
		face_no = i;
		break;
	    }
	}
	if (face_no == bot->num_faces) {
	    bu_vls_printf(s->log_str, "ERROR: selected BOT face was not found\n");
	    s->e_inpara = 0;
	    return BRLCAD_ERROR;
	}
    }

    if (face_no == bot->num_faces) {
	for (size_t i = 0; i < bot->num_faces; i++)
	    bot->thickness[i] = thickness;
    } else {
	bot->thickness[face_no] = thickness;
    }
    s->e_inpara = 0;
    return BRLCAD_OK;
}

int
ecmd_bot_flags(struct rt_edit *s)
{
    struct rt_bot_internal *bot = (struct rt_bot_internal *)s->es_int.idb_ptr;
    RT_BOT_CK_MAGIC(bot);

    if (s->e_inpara >= 1) {
	/* Descriptor path: set flags directly from e_para[0] */
	int flags;
	if (bot_integer_param(s, 0, 0, UCHAR_MAX, "BOT flags", &flags) != BRLCAD_OK) {
	    s->e_inpara = 0;
	    return BRLCAD_ERROR;
	}
	bot->bot_flags = (unsigned char)flags;
	s->e_inpara = 0;
    } else {
	/* Interactive path: use callback */
	bu_clbk_t f = NULL;
	void *d = NULL;
	rt_edit_map_clbk_get(&f, &d, s->m, ECMD_BOT_FLAGS, BU_CLBK_DURING);
	if (f)
	    (*f)(0, NULL, d, s);
    }

    return BRLCAD_OK;
}

int
ecmd_bot_fmode(struct rt_edit *s)
{
    struct rt_bot_edit *b = (struct rt_bot_edit *)s->ipe_ptr;
    struct rt_bot_internal *bot = (struct rt_bot_internal *)s->es_int.idb_ptr;
    RT_BOT_CK_MAGIC(bot);

    if (s->e_inpara >= 1) {
	/* Descriptor path: set face mode bit for selected face from e_para[0] */
	int face_mode;
	if (bot_integer_param(s, 0, 0, 1, "BOT face mode", &face_mode) != BRLCAD_OK) {
	    s->e_inpara = 0;
	    return BRLCAD_ERROR;
	}
	int face_no = -1;
	if (b->bot_verts[0] >= 0 && b->bot_verts[1] >= 0 && b->bot_verts[2] >= 0) {
	    for (size_t i = 0; i < bot->num_faces; i++) {
		if (bot->faces[i*3] == b->bot_verts[0] &&
			bot->faces[i*3+1] == b->bot_verts[1] &&
			bot->faces[i*3+2] == b->bot_verts[2]) {
		    face_no = (int)i;
		    break;
		}
	    }
	}
	if (face_no >= 0 && bot->face_mode) {
	    if (face_mode)
		BU_BITSET(bot->face_mode, face_no);
	    else
		BU_BITCLR(bot->face_mode, face_no);
	}
	s->e_inpara = 0;
    } else {
	/* Interactive path: use callback */
	bu_clbk_t f = NULL;
	void *d = NULL;
	rt_edit_map_clbk_get(&f, &d, s->m, ECMD_BOT_FMODE, BU_CLBK_DURING);
	if (f)
	    (*f)(0, NULL, d, s);
    }

    return BRLCAD_OK;
}

int
ecmd_bot_fdel(struct rt_edit *s)
{
    struct rt_bot_internal *bot =
	(struct rt_bot_internal *)s->es_int.idb_ptr;
    struct rt_bot_edit *b = (struct rt_bot_edit *)s->ipe_ptr;

    int j, face_no;

    RT_BOT_CK_MAGIC(bot);

    if (b->bot_verts[0] < 0 || b->bot_verts[1] < 0 || b->bot_verts[2] < 0) {
	bu_log("No Face selected!\n");
	return BRLCAD_ERROR;
    }

    face_no = -1;
    for (size_t i=0; i < bot->num_faces; i++) {
	if (b->bot_verts[0] == bot->faces[i*3] &&
		b->bot_verts[1] == bot->faces[i*3+1] &&
		b->bot_verts[2] == bot->faces[i*3+2])
	{
	    face_no = i;
	    break;
	}
    }
    if (face_no < 0) {
	bu_log("Cannot find selected face!\n");
	return BRLCAD_ERROR;
    }
    bot->num_faces--;
    for (size_t i=face_no; i<bot->num_faces; i++) {
	j = i + 1;
	bot->faces[3*i] = bot->faces[3*j];
	bot->faces[3*i + 1] = bot->faces[3*j + 1];
	bot->faces[3*i + 2] = bot->faces[3*j + 2];
	if (bot->thickness)
	    bot->thickness[i] = bot->thickness[j];
    }

    if (bot->face_mode) {
	struct bu_bitv *new_bitv;

	new_bitv = bu_bitv_new(bot->num_faces);
	for (size_t i=0; i<(size_t)face_no; i++) {
	    if (BU_BITTEST(bot->face_mode, i))
		BU_BITSET(new_bitv, i);
	}
	for (size_t i=face_no; i<bot->num_faces; i++) {
	    j = i+1;
	    if (BU_BITTEST(bot->face_mode, j))
		BU_BITSET(new_bitv, i);
	}
	bu_bitv_free(bot->face_mode);
	bot->face_mode = new_bitv;
    }
    b->bot_verts[0] = -1;
    b->bot_verts[1] = -1;
    b->bot_verts[2] = -1;

    return BRLCAD_OK;
}

/*
 * Move a list of vertices by a common XYZ delta.
 *
 * e_para[0..2]       = ΔX ΔY ΔZ (local units, converted to base)
 * e_para[3..N+2]     = N vertex indices (N = e_inpara - 3)
 * e_inpara >= 4
 */
static int
bot_vertex_index(struct rt_edit *s, int param, size_t vertex_count, int *vertex)
{
    fastf_t index = s->e_para[param];
    if (!isfinite(index) || index < 0.0 ||
	index >= (fastf_t)vertex_count || index > (fastf_t)INT_MAX ||
	!ZERO(index - floor(index))) {
	bu_vls_printf(s->log_str,
		"ERROR: invalid vertex index %g (valid range [0, %zu))\n",
		index, vertex_count);
	return BRLCAD_ERROR;
    }
    *vertex = (int)index;
    return BRLCAD_OK;
}


static int
bot_selection_index(struct rt_edit *s, int param, size_t vertex_count,
	int *vertex)
{
    fastf_t index = s->e_para[param];
    if (!isfinite(index) || index < -1.0 ||
	index >= (fastf_t)vertex_count || index > (fastf_t)INT_MAX ||
	!ZERO(index - floor(index))) {
	bu_vls_printf(s->log_str,
		"ERROR: invalid selection index %g (valid range [-1, %zu))\n",
		index, vertex_count);
	return BRLCAD_ERROR;
    }
    *vertex = (int)index;
    return BRLCAD_OK;
}


static int
ecmd_bot_movev_list(struct rt_edit *s)
{
    struct rt_bot_internal *bot =
	(struct rt_bot_internal *)s->es_int.idb_ptr;
    RT_BOT_CK_MAGIC(bot);

    if (s->e_inpara < 4) {
	bu_vls_printf(s->log_str,
		"ERROR: ECMD_BOT_MOVEV_LIST needs ΔX ΔY ΔZ and at least one vertex index (e_inpara >= 4)\n");
	s->e_inpara = 0;
	return BRLCAD_ERROR;
    }

    vect_t delta;
    delta[0] = s->e_para[0] * s->local2base;
    delta[1] = s->e_para[1] * s->local2base;
    delta[2] = s->e_para[2] * s->local2base;
    if (!isfinite(delta[0]) || !isfinite(delta[1]) || !isfinite(delta[2])) {
	bu_vls_printf(s->log_str, "ERROR: BOT vertex delta must be finite\n");
	s->e_inpara = 0;
	return BRLCAD_ERROR;
    }

    int n_verts = s->e_inpara - 3;
    for (int i = 0; i < n_verts; i++) {
	int vi;
	if (bot_vertex_index(s, 3 + i, bot->num_vertices, &vi) != BRLCAD_OK) {
	    s->e_inpara = 0;
	    return BRLCAD_ERROR;
	}
    }
    for (int i = 0; i < n_verts; i++) {
	int vi = (int)s->e_para[3 + i];
	VADD2(&bot->vertices[vi * 3], &bot->vertices[vi * 3], delta);
    }

    s->e_inpara = 0;
    return BRLCAD_OK;
}

/*
 * Split the currently selected edge (bot_verts[0], bot_verts[1]) by:
 *   1. Computing the midpoint M of the edge.
 *   2. Adding M as a new vertex (index = num_vertices).
 *   3. For each triangle that shares the edge, replacing it with two
 *      triangles that share the new vertex.
 * No e_para needed.
 */
static int
bot_face_edge_other(const int *face, int v0, int v1)
{
    if ((face[0] == v0 && face[1] == v1) ||
	(face[0] == v1 && face[1] == v0))
	return face[2];
    if ((face[1] == v0 && face[2] == v1) ||
	(face[1] == v1 && face[2] == v0))
	return face[0];
    if ((face[2] == v0 && face[0] == v1) ||
	(face[2] == v1 && face[0] == v0))
	return face[1];
    return -1;
}

static int
ecmd_bot_esplit(struct rt_edit *s)
{
    struct rt_bot_edit *b = (struct rt_bot_edit *)s->ipe_ptr;
    struct rt_bot_internal *bot =
	(struct rt_bot_internal *)s->es_int.idb_ptr;
    RT_BOT_CK_MAGIC(bot);

    int v0 = b->bot_verts[0];
    int v1 = b->bot_verts[1];
    if (v0 < 0 || v1 < 0 || v0 == v1 ||
	(size_t)v0 >= bot->num_vertices || (size_t)v1 >= bot->num_vertices ||
	b->bot_verts[2] >= 0) {
	bu_vls_printf(s->log_str,
		"ERROR: ECMD_BOT_ESPLIT requires a single edge selection "
		"(ECMD_BOT_PICKE first)\n");
	return BRLCAD_ERROR;
    }

    size_t incident_faces = 0;
    for (size_t fi = 0; fi < bot->num_faces; fi++) {
	if (bot_face_edge_other(&bot->faces[fi * 3], v0, v1) >= 0)
	    incident_faces++;
    }
    if (!incident_faces) {
	bu_vls_printf(s->log_str, "ERROR: selected BOT edge was not found\n");
	return BRLCAD_ERROR;
    }

    /* Compute midpoint */
    point_t mid;
    VADD2SCALE(mid, &bot->vertices[v0*3], &bot->vertices[v1*3], 0.5);

    /* Add midpoint vertex */
    int new_vi = (int)bot->num_vertices;
    bot->num_vertices++;
    bot->vertices = (fastf_t *)bu_realloc(bot->vertices,
	    bot->num_vertices * 3 * sizeof(fastf_t), "bot vertices");
    VMOVE(&bot->vertices[new_vi * 3], mid);

    /* Find and replace every face containing the edge v0–v1 */
    size_t orig_nf = bot->num_faces;
    size_t *new_face_parents = bot->face_mode && orig_nf ?
	(size_t *)bu_malloc(orig_nf * sizeof(size_t), "split BOT face parents") :
	NULL;
    for (size_t fi = 0; fi < orig_nf; fi++) {
	int other = bot_face_edge_other(&bot->faces[fi * 3], v0, v1);
	if (other < 0)
	    continue;   /* edge not in this face */

	/* Replace this face with face (v0, new_vi, other) */
	bot->faces[fi*3]   = v0;
	bot->faces[fi*3+1] = new_vi;
	bot->faces[fi*3+2] = other;

	/* Append new face (new_vi, v1, other) */
	bot->num_faces++;
	bot->faces = (int *)bu_realloc(bot->faces,
		bot->num_faces * 3 * sizeof(int), "bot faces");
	bot->faces[(bot->num_faces-1)*3]   = new_vi;
	bot->faces[(bot->num_faces-1)*3+1] = v1;
	bot->faces[(bot->num_faces-1)*3+2] = other;
	if (new_face_parents)
	    new_face_parents[bot->num_faces - orig_nf - 1] = fi;

	if (bot->thickness) {
	    bot->thickness = (fastf_t *)bu_realloc(bot->thickness,
		    bot->num_faces * sizeof(fastf_t), "bot thickness");
	    bot->thickness[bot->num_faces-1] = bot->thickness[fi];
	}
    }

    if (new_face_parents) {
	struct bu_bitv *new_face_mode = bu_bitv_new(bot->num_faces);
	for (size_t fi = 0; fi < orig_nf; fi++) {
	    if (BU_BITTEST(bot->face_mode, fi))
		BU_BITSET(new_face_mode, fi);
	}
	for (size_t fi = orig_nf; fi < bot->num_faces; fi++) {
	    if (BU_BITTEST(bot->face_mode, new_face_parents[fi - orig_nf]))
		BU_BITSET(new_face_mode, fi);
	}
	bu_bitv_free(bot->face_mode);
	bot->face_mode = new_face_mode;
	bu_free(new_face_parents, "split BOT face parents");
    }

    b->bot_verts[0] = -1;
    b->bot_verts[1] = -1;
    return BRLCAD_OK;
}

/*
 * Split the currently selected face (bot_verts[0..2]) into three triangles
 * by inserting the face centroid as a new vertex.
 * No e_para needed.
 */
static int
ecmd_bot_fsplit(struct rt_edit *s)
{
    struct rt_bot_edit *b = (struct rt_bot_edit *)s->ipe_ptr;
    struct rt_bot_internal *bot =
	(struct rt_bot_internal *)s->es_int.idb_ptr;
    RT_BOT_CK_MAGIC(bot);

    int v0 = b->bot_verts[0];
    int v1 = b->bot_verts[1];
    int v2 = b->bot_verts[2];
    if (v0 < 0 || v1 < 0 || v2 < 0) {
	bu_vls_printf(s->log_str,
		"ERROR: ECMD_BOT_FSPLIT requires a face selection "
		"(ECMD_BOT_PICKT first)\n");
	return BRLCAD_ERROR;
    }

    /* Find the face index */
    int face_no = -1;
    for (size_t fi = 0; fi < bot->num_faces; fi++) {
	if (bot->faces[fi*3] == v0 && bot->faces[fi*3+1] == v1 &&
		bot->faces[fi*3+2] == v2) {
	    face_no = (int)fi;
	    break;
	}
    }
    if (face_no < 0) {
	bu_vls_printf(s->log_str,
		"ERROR: ECMD_BOT_FSPLIT: selected face not found\n");
	return BRLCAD_ERROR;
    }

    /* Compute centroid */
    point_t cen;
    VADD3(cen, &bot->vertices[v0*3],
	  &bot->vertices[v1*3],
	  &bot->vertices[v2*3]);
    VSCALE(cen, cen, 1.0/3.0);

    /* Add centroid as new vertex */
    int new_vi = (int)bot->num_vertices;
    bot->num_vertices++;
    bot->vertices = (fastf_t *)bu_realloc(bot->vertices,
	    bot->num_vertices * 3 * sizeof(fastf_t), "bot vertices");
    VMOVE(&bot->vertices[new_vi * 3], cen);

    /* Get original face thickness (if any) */
    fastf_t orig_thick = bot->thickness ? bot->thickness[face_no] : 0.0;

    /* Replace the selected face with triangle (v0, v1, new_vi) */
    bot->faces[face_no*3]   = v0;
    bot->faces[face_no*3+1] = v1;
    bot->faces[face_no*3+2] = new_vi;

    /* Append (v1, v2, new_vi) */
    bot->num_faces++;
    bot->faces = (int *)bu_realloc(bot->faces,
	    bot->num_faces * 3 * sizeof(int), "bot faces");
    bot->faces[(bot->num_faces-1)*3]   = v1;
    bot->faces[(bot->num_faces-1)*3+1] = v2;
    bot->faces[(bot->num_faces-1)*3+2] = new_vi;
    if (bot->thickness) {
	bot->thickness = (fastf_t *)bu_realloc(bot->thickness,
		bot->num_faces * sizeof(fastf_t), "bot thickness");
	bot->thickness[bot->num_faces-1] = orig_thick;
    }

    /* Append (v2, v0, new_vi) */
    bot->num_faces++;
    bot->faces = (int *)bu_realloc(bot->faces,
	    bot->num_faces * 3 * sizeof(int), "bot faces");
    bot->faces[(bot->num_faces-1)*3]   = v2;
    bot->faces[(bot->num_faces-1)*3+1] = v0;
    bot->faces[(bot->num_faces-1)*3+2] = new_vi;
    if (bot->thickness) {
	bot->thickness = (fastf_t *)bu_realloc(bot->thickness,
		bot->num_faces * sizeof(fastf_t), "bot thickness");
	bot->thickness[bot->num_faces-1] = orig_thick;
    }

    /* Handle face_mode bitfield */
    if (bot->face_mode) {
	int orig_set = BU_BITTEST(bot->face_mode, face_no) ? 1 : 0;
	struct bu_bitv *new_bv = bu_bitv_new(bot->num_faces);
	/* copy all bits up to bot->num_faces-2 (the two new faces) */
	for (size_t i = 0; i < (size_t)(bot->num_faces - 2); i++) {
	    if (BU_BITTEST(bot->face_mode, i))
		BU_BITSET(new_bv, i);
	}
	if (orig_set) {
	    BU_BITSET(new_bv, bot->num_faces - 2);
	    BU_BITSET(new_bv, bot->num_faces - 1);
	}
	bu_bitv_free(bot->face_mode);
	bot->face_mode = new_bv;
    }

    b->bot_verts[0] = -1;
    b->bot_verts[1] = -1;
    b->bot_verts[2] = -1;
    return BRLCAD_OK;
}

/* Fuse duplicate vertices within model tolerance.
 * Calls rt_bot_vertex_fuse() which compacts the vertex array and updates
 * face indices.  No e_para values are needed. */
static int
ecmd_bot_vertex_fuse(struct rt_edit *s)
{
    struct rt_bot_internal *bot = (struct rt_bot_internal *)s->es_int.idb_ptr;
    RT_BOT_CK_MAGIC(bot);

    int n = rt_bot_vertex_fuse(bot, s->tol);
    if (n < 0) {
	bu_vls_printf(s->log_str,
		"ERROR: ECMD_BOT_VERTEX_FUSE: rt_bot_vertex_fuse failed\n");
	return BRLCAD_ERROR;
    }
    bu_vls_printf(s->log_str,
	    "ECMD_BOT_VERTEX_FUSE: removed %d duplicate vertices "
	    "(%zu remain)\n", n, bot->num_vertices);
    return BRLCAD_OK;
}

/* Remove duplicate faces.
 * Calls rt_bot_face_fuse(); no e_para values are needed. */
static int
ecmd_bot_face_fuse(struct rt_edit *s)
{
    struct rt_bot_internal *bot = (struct rt_bot_internal *)s->es_int.idb_ptr;
    RT_BOT_CK_MAGIC(bot);

    int n = rt_bot_face_fuse(bot);
    if (n < 0) {
	bu_vls_printf(s->log_str,
		"ERROR: ECMD_BOT_FACE_FUSE: rt_bot_face_fuse failed\n");
	return BRLCAD_ERROR;
    }
    bu_vls_printf(s->log_str,
	    "ECMD_BOT_FACE_FUSE: removed %d duplicate faces "
	    "(%zu remain)\n", n, bot->num_faces);
    return BRLCAD_OK;
}

/** Numeric points are local; mouse points are already in model units. */
static int
bot_edit_target_point(point_t target, struct rt_edit *s)
{
    if (s->e_mvalid) {
	VMOVE(target, s->e_mparam);
	return 1;
    }
    if (s->e_inpara == 3) {
	point_t model_point;
	VSCALE(model_point, s->e_para, s->local2base);
	if (s->mv_context)
	    MAT4X3PNT(target, s->e_invmat, model_point);
	else
	    VMOVE(target, model_point);
	return 1;
    }
    if (s->e_inpara) {
	bu_vls_printf(s->log_str, "x y z coordinates required for point movement\n");
	bu_clbk_t f = NULL;
	void *d = NULL;
	rt_edit_map_clbk_get(&f, &d, s->m, ECMD_PRINT_RESULTS, BU_CLBK_DURING);
	if (f)
	    (*f)(0, NULL, d, NULL);
    }
    return 0;
}

void
ecmd_bot_movev(struct rt_edit *s)
{
    struct rt_bot_edit *b = (struct rt_bot_edit *)s->ipe_ptr;
    struct rt_bot_internal *bot = (struct rt_bot_internal *)s->es_int.idb_ptr;
    int vert;
    point_t new_pt = VINIT_ZERO;
    RT_BOT_CK_MAGIC(bot);

    if (b->bot_verts[0] < 0) {
	bu_log("No BOT point selected\n");
	return;
    }

    if (b->bot_verts[1] >= 0 && b->bot_verts[2] >= 0) {
	bu_log("A triangle is selected, not a BOT point!\n");
	return;
    }

    if (b->bot_verts[1] >= 0) {
	bu_log("An edge is selected, not a BOT point!\n");
	return;
    }

    vert = b->bot_verts[0];
    if (!bot_edit_target_point(new_pt, s))
	return;

    VMOVE(&bot->vertices[vert*3], new_pt);
}

void
ecmd_bot_movee(struct rt_edit *s)
{
    struct rt_bot_edit *b = (struct rt_bot_edit *)s->ipe_ptr;
    struct rt_bot_internal *bot = (struct rt_bot_internal *)s->es_int.idb_ptr;
    int v1, v2;
    vect_t diff;
    point_t new_pt = VINIT_ZERO;
    bu_clbk_t f = NULL;
    void *d = NULL;
    RT_BOT_CK_MAGIC(bot);

    if (b->bot_verts[0] < 0 || b->bot_verts[1] < 0) {
	bu_vls_printf(s->log_str, "No BOT edge selected\n");
	rt_edit_map_clbk_get(&f, &d, s->m, ECMD_PRINT_RESULTS, BU_CLBK_DURING);
	if (f)
	    (*f)(0, NULL, d, NULL);
	return;
    }

    if (b->bot_verts[2] >= 0) {
	bu_log("A triangle is selected, not a BOT edge!\n");
	return;
    }
    v1 = b->bot_verts[0];
    v2 = b->bot_verts[1];
    if (!bot_edit_target_point(new_pt, s))
	return;

    VSUB2(diff, new_pt, &bot->vertices[v1*3]);
    VMOVE(&bot->vertices[v1*3], new_pt);
    VADD2(&bot->vertices[v2*3], &bot->vertices[v2*3], diff);
}

void
ecmd_bot_movet(struct rt_edit *s)
{
    struct rt_bot_edit *b = (struct rt_bot_edit *)s->ipe_ptr;
    struct rt_bot_internal *bot = (struct rt_bot_internal *)s->es_int.idb_ptr;
    int v1, v2, v3;
    point_t new_pt = VINIT_ZERO;
    vect_t diff;
    bu_clbk_t f = NULL;
    void *d = NULL;
    RT_BOT_CK_MAGIC(bot);

    if (b->bot_verts[0] < 0 || b->bot_verts[1] < 0 || b->bot_verts[2] < 0) {
	bu_vls_printf(s->log_str, "No BOT triangle selected\n");
	rt_edit_map_clbk_get(&f, &d, s->m, ECMD_PRINT_RESULTS, BU_CLBK_DURING);
	if (f)
	    (*f)(0, NULL, d, NULL);
	return;
    }
    v1 = b->bot_verts[0];
    v2 = b->bot_verts[1];
    v3 = b->bot_verts[2];

    if (!bot_edit_target_point(new_pt, s))
	return;

    VSUB2(diff, new_pt, &bot->vertices[v1*3]);
    VMOVE(&bot->vertices[v1*3], new_pt);
    VADD2(&bot->vertices[v2*3], &bot->vertices[v2*3], diff);
    VADD2(&bot->vertices[v3*3], &bot->vertices[v3*3], diff);
}

int
ecmd_bot_pickv(struct rt_edit *s, const vect_t mousevec)
{
    struct rt_bot_edit *b = (struct rt_bot_edit *)s->ipe_ptr;
    vect_t pos_view = VINIT_ZERO;	/* Unrotated view space pos */
    struct rt_bot_internal *bot = (struct rt_bot_internal *)s->es_int.idb_ptr;
    int tmp_vert;
    char tmp_msg[256];
    point_t selected_pt;
    bu_clbk_t f = NULL;
    void *d = NULL;

    RT_BOT_CK_MAGIC(bot);

    MAT4X3PNT(pos_view, s->vp->gv_model2view, s->curr_e_axes_pos);
    pos_view[X] = mousevec[X];
    pos_view[Y] = mousevec[Y];

    tmp_vert = rt_bot_find_v_nearest_pt2(bot, pos_view, s->vp->gv_model2view);
    if (tmp_vert < 0) {
	bu_vls_printf(s->log_str, "ECMD_BOT_PICKV: unable to find a vertex!\n");
	rt_edit_map_clbk_get(&f, &d, s->m, ECMD_PRINT_RESULTS, BU_CLBK_DURING);
	if (f)
	    (*f)(0, NULL, d, NULL);
	return BRLCAD_ERROR;
    }

    b->bot_verts[0] = tmp_vert;
    b->bot_verts[1] = -1;
    b->bot_verts[2] = -1;
    VSCALE(selected_pt, &bot->vertices[tmp_vert*3], s->base2local);
    sprintf(tmp_msg, "picked point at (%g %g %g), vertex #%d\n", V3ARGS(selected_pt), tmp_vert);
    bu_vls_printf(s->log_str, "%s", tmp_msg);
    rt_edit_map_clbk_get(&f, &d, s->m, ECMD_PRINT_RESULTS, BU_CLBK_DURING);
    if (f)
	(*f)(0, NULL, d, NULL);

    edit_abs_tra(s, pos_view);
    return BRLCAD_OK;
}

int
ecmd_bot_picke(struct rt_edit *s, const vect_t mousevec)
{
    struct rt_bot_edit *b = (struct rt_bot_edit *)s->ipe_ptr;
    vect_t pos_view = VINIT_ZERO;	/* Unrotated view space pos */
    struct rt_bot_internal *bot = (struct rt_bot_internal *)s->es_int.idb_ptr;
    int vert1, vert2;
    char tmp_msg[256];
    point_t from_pt, to_pt;
    bu_clbk_t f = NULL;
    void *d = NULL;

    RT_BOT_CK_MAGIC(bot);

    MAT4X3PNT(pos_view, s->vp->gv_model2view, s->curr_e_axes_pos);
    pos_view[X] = mousevec[X];
    pos_view[Y] = mousevec[Y];

    if (rt_bot_find_e_nearest_pt2(&vert1, &vert2, bot, pos_view, s->vp->gv_model2view)) {
	bu_vls_printf(s->log_str, "ECMD_BOT_PICKE: unable to find an edge!\n");
	rt_edit_map_clbk_get(&f, &d, s->m, ECMD_PRINT_RESULTS, BU_CLBK_DURING);
	if (f)
	    (*f)(0, NULL, d, NULL);
	return BRLCAD_ERROR;
    }

    b->bot_verts[0] = vert1;
    b->bot_verts[1] = vert2;
    b->bot_verts[2] = -1;
    VSCALE(from_pt, &bot->vertices[vert1*3], s->base2local);
    VSCALE(to_pt, &bot->vertices[vert2*3], s->base2local);
    sprintf(tmp_msg, "picked edge from (%g %g %g) to (%g %g %g)\n", V3ARGS(from_pt), V3ARGS(to_pt));
    bu_vls_printf(s->log_str, "%s", tmp_msg);
    rt_edit_map_clbk_get(&f, &d, s->m, ECMD_PRINT_RESULTS, BU_CLBK_DURING);
    if (f)
	(*f)(0, NULL, d, NULL);

    edit_abs_tra(s, pos_view);
    return BRLCAD_OK;
}

void
ecmd_bot_pickt(struct rt_edit *s, const vect_t mousevec)
{
    struct rt_bot_internal *bot = (struct rt_bot_internal *)s->es_int.idb_ptr;
    struct rt_bot_edit *b = (struct rt_bot_edit *)s->ipe_ptr;
    point_t start_pt, tmp;
    vect_t dir;
    size_t i;
    int hits;
    int hit_verts[3] = {-1, -1, -1};
    point_t pt1, pt2, pt3;
    struct bu_vls vls = BU_VLS_INIT_ZERO;

    RT_BOT_CK_MAGIC(bot);

    VSET(tmp, mousevec[X], mousevec[Y], 0.0);
    MAT4X3PNT(start_pt, s->vp->gv_view2model, tmp);
    VSET(tmp, 0, 0, 1);
    MAT4X3VEC(dir, s->vp->gv_view2model, tmp);

    bu_vls_strcat(&vls, " {");
    hits = 0;
    for (i=0; i<bot->num_faces; i++) {
	int v1 = bot->faces[i*3];
	int v2 = bot->faces[i*3+1];
	int v3 = bot->faces[i*3+2];
	VMOVE(pt1, &bot->vertices[v1*3]);
	VMOVE(pt2, &bot->vertices[v2*3]);
	VMOVE(pt3, &bot->vertices[v3*3]);

	if (bg_isect_tri_line(&tmp, start_pt, dir, pt1, pt2, pt3)) {
	    if (hits == 0) {
		hit_verts[0] = v1;
		hit_verts[1] = v2;
		hit_verts[2] = v3;
	    }
	    hits++;
	    bu_vls_printf(&vls, " { %d %d %d }", v1, v2, v3);
	}
    }
    bu_vls_strcat(&vls, " } ");

    if (hits == 0) {
	b->bot_verts[0] = -1;
	b->bot_verts[1] = -1;
	b->bot_verts[2] = -1;
	bu_vls_free(&vls);
    } else if (hits == 1) {
	b->bot_verts[0] = hit_verts[0];
	b->bot_verts[1] = hit_verts[1];
	b->bot_verts[2] = hit_verts[2];
	bu_vls_free(&vls);
    } else {
	// Set bot->mode using the callback
	void *usr_bk = s->u_ptr;
	s->u_ptr = &vls;

	bu_clbk_t f = NULL;
	void *d = NULL;
	rt_edit_map_clbk_get(&f, &d, s->m, ECMD_BOT_PICKT, BU_CLBK_DURING);
	if (f)
	    (*f)(0, NULL, d, s);

	s->u_ptr = usr_bk;
	bu_vls_free(&vls);
    }
}

C_DECL int
rt_edit_bot_edit(struct rt_edit *s)
{
    struct rt_bot_edit *b = (struct rt_bot_edit *)s->ipe_ptr;
    switch (s->edit_flag) {
	case RT_PARAMS_EDIT_SCALE:
	    /* scale the solid uniformly about its vertex point */
	    b->bot_verts[0] = -1;
	    b->bot_verts[1] = -1;
	    b->bot_verts[2] = -1;
	    return edit_sscale(s);
	case RT_PARAMS_EDIT_TRANS:
	    /* translate solid */
	    b->bot_verts[0] = -1;
	    b->bot_verts[1] = -1;
	    b->bot_verts[2] = -1;
	    edit_stra(s);
	    break;
	case RT_PARAMS_EDIT_ROT:
	    /* rot solid about vertex */
	    b->bot_verts[0] = -1;
	    b->bot_verts[1] = -1;
	    b->bot_verts[2] = -1;
	    edit_srot(s);
	    break;
	case ECMD_BOT_MODE:
	    return ecmd_bot_mode(s);
	case ECMD_BOT_ORIENT:
	    return ecmd_bot_orient(s);
	case ECMD_BOT_THICK:
	    return ecmd_bot_thick(s);
	case ECMD_BOT_FLAGS:
	    return ecmd_bot_flags(s);
	case ECMD_BOT_FMODE:
	    return ecmd_bot_fmode(s);
	case ECMD_BOT_FDEL:
	    if (ecmd_bot_fdel(s) != BRLCAD_OK)
		return -1;
	    break;
	case ECMD_BOT_MOVEV_LIST:
	    return ecmd_bot_movev_list(s);
	case ECMD_BOT_ESPLIT:
	    return ecmd_bot_esplit(s);
	case ECMD_BOT_FSPLIT:
	    return ecmd_bot_fsplit(s);
	case ECMD_BOT_VERTEX_FUSE:
	    return ecmd_bot_vertex_fuse(s);
	case ECMD_BOT_FACE_FUSE:
	    return ecmd_bot_face_fuse(s);
	case ECMD_BOT_MOVEV:
	    ecmd_bot_movev(s);
	    break;
	case ECMD_BOT_MOVEE:
	    ecmd_bot_movee(s);
	    break;
	case ECMD_BOT_MOVET:
	    ecmd_bot_movet(s);
	    break;
	case ECMD_BOT_PICKV:
	case ECMD_BOT_PICKE:
	case ECMD_BOT_PICKT: {
	    int n = s->edit_flag == ECMD_BOT_PICKV ? 1 :
		(s->edit_flag == ECMD_BOT_PICKE ? 2 : 3);
	    if (s->e_inpara >= n) {
		struct rt_bot_internal *bot =
		    (struct rt_bot_internal *)s->es_int.idb_ptr;
		int selected[3] = {-1, -1, -1};
		for (int i = 0; i < n; ++i) {
		    if (bot_selection_index(s, i, bot->num_vertices,
				 &selected[i]) != BRLCAD_OK) {
			s->e_inpara = 0;
			return BRLCAD_ERROR;
		    }
		}
		if (n > 1) {
		    int clear_selection = 1;
		    int has_unselected = 0;
		    for (int i = 0; i < n; ++i) {
			clear_selection = clear_selection && selected[i] == -1;
			has_unselected = has_unselected || selected[i] == -1;
		    }
		    if (has_unselected && !clear_selection) {
			bu_vls_printf(s->log_str,
				"ERROR: BOT edge and face selections must be complete\n");
			s->e_inpara = 0;
			return BRLCAD_ERROR;
		    }
		    int found = 0;
		    int distinct = selected[0] != selected[1] &&
			(n == 2 || (selected[0] != selected[2] &&
				    selected[1] != selected[2]));
		    for (size_t fi = 0; !clear_selection && distinct &&
			fi < bot->num_faces; ++fi) {
			const int *face = &bot->faces[fi * 3];
			if (n == 3) {
			    found = face[0] == selected[0] &&
				face[1] == selected[1] &&
				face[2] == selected[2];
			} else {
			    int has_first = 0;
			    int has_second = 0;
			    for (int j = 0; j < 3; ++j) {
				has_first |= face[j] == selected[0];
				has_second |= face[j] == selected[1];
			    }
			    found = has_first && has_second;
			}
			if (found)
			    break;
		    }
		    if (!clear_selection && !found) {
			bu_vls_printf(s->log_str, "ERROR: selected BOT %s not found\n",
				n == 2 ? "edge" : "face");
			s->e_inpara = 0;
			return BRLCAD_ERROR;
		    }
		}
		for (int i = 0; i < 3; ++i)
		    b->bot_verts[i] = selected[i];
		s->e_inpara = 0;
	    }
	    break;
	}
	default:
	    return edit_generic(s);
    }

    return 0;
}

C_DECL int
rt_edit_bot_edit_xy(
	struct rt_edit *s,
	const vect_t mousevec
	)
{
    vect_t pos_view = VINIT_ZERO;       /* Unrotated view space pos */
    vect_t temp = VINIT_ZERO;

    switch (s->edit_flag) {
	case RT_PARAMS_EDIT_SCALE:
	case ECMD_BOT_MODE :
	case ECMD_BOT_ORIENT:
	case ECMD_BOT_THICK:
	case ECMD_BOT_FMODE:
	case ECMD_BOT_FDEL :
	case ECMD_BOT_FLAGS:
	case ECMD_BOT_VERTEX_FUSE:
	case ECMD_BOT_FACE_FUSE:
	    edit_sscale_xy(s, mousevec);
	    return 0;
	case RT_PARAMS_EDIT_TRANS:
	    edit_stra_xy(&pos_view, s, mousevec);
	    break;
	case ECMD_BOT_PICKV:
	    if (ecmd_bot_pickv(s, mousevec) != BRLCAD_OK)
		return BRLCAD_ERROR;
	    return BRLCAD_OK;
	case ECMD_BOT_PICKE:
	    if (ecmd_bot_picke(s, mousevec) != BRLCAD_OK)
		return BRLCAD_ERROR;
	    return BRLCAD_OK;
	case ECMD_BOT_PICKT:
	    ecmd_bot_pickt(s, mousevec);
	    return BRLCAD_OK;
	case ECMD_BOT_MOVEV:
	case ECMD_BOT_MOVEE:
	case ECMD_BOT_MOVET:
	    MAT4X3PNT(pos_view, s->vp->gv_model2view, s->curr_e_axes_pos);
	    pos_view[X] = mousevec[X];
	    pos_view[Y] = mousevec[Y];
	    MAT4X3PNT(temp, s->vp->gv_view2model, pos_view);
	    MAT4X3PNT(s->e_mparam, s->e_invmat, temp);
	    s->e_mvalid = 1;
	    break;
	default:
	    return edit_generic_xy(s, mousevec);
    }

    edit_abs_tra(s, pos_view);

    return 0;
}

/* ================================================================== *
 * Descriptor                                                          *
 * ================================================================== */

/* Enum tables for MODE and ORIENT */
static const char *bot_mode_labels[] = {
    "surface", "solid", "plate", "plate_nocos", NULL
};
static const int bot_mode_ids[] = {
    RT_BOT_SURFACE, RT_BOT_SOLID, RT_BOT_PLATE, RT_BOT_PLATE_NOCOS
};

static const char *bot_orient_labels[] = {
    "unoriented", "ccw", "cw", NULL
};
static const int bot_orient_ids[] = {
    RT_BOT_UNORIENTED, RT_BOT_CCW, RT_BOT_CW
};

static const struct rt_edit_param_desc bot_pickv_params[] = {
    { "vertex_index", "Vertex Index", RT_EDIT_PARAM_INTEGER, 0,
      -1.0, RT_EDIT_PARAM_NO_LIMIT, "count", 0, NULL, NULL, NULL }
};

static const struct rt_edit_param_desc bot_picke_params[] = {
    { "v1", "Vertex 1", RT_EDIT_PARAM_INTEGER, 0,
      -1.0, RT_EDIT_PARAM_NO_LIMIT, "count", 0, NULL, NULL, NULL },
    { "v2", "Vertex 2", RT_EDIT_PARAM_INTEGER, 1,
      -1.0, RT_EDIT_PARAM_NO_LIMIT, "count", 0, NULL, NULL, NULL }
};

static const struct rt_edit_param_desc bot_pickt_params[] = {
    { "v1", "Vertex 1", RT_EDIT_PARAM_INTEGER, 0,
      -1.0, RT_EDIT_PARAM_NO_LIMIT, "count", 0, NULL, NULL, NULL },
    { "v2", "Vertex 2", RT_EDIT_PARAM_INTEGER, 1,
      -1.0, RT_EDIT_PARAM_NO_LIMIT, "count", 0, NULL, NULL, NULL },
    { "v3", "Vertex 3", RT_EDIT_PARAM_INTEGER, 2,
      -1.0, RT_EDIT_PARAM_NO_LIMIT, "count", 0, NULL, NULL, NULL }
};

static const struct rt_edit_param_desc bot_point_params[] = {
    { "pos", "Position", RT_EDIT_PARAM_POINT, 0,
      RT_EDIT_PARAM_NO_LIMIT, RT_EDIT_PARAM_NO_LIMIT, "length",
      0, NULL, NULL, NULL }
};

static const struct rt_edit_param_desc bot_delta_params[] = {
    { "delta", "Delta", RT_EDIT_PARAM_VECTOR, 0,
      RT_EDIT_PARAM_NO_LIMIT, RT_EDIT_PARAM_NO_LIMIT, "length",
      0, NULL, NULL, NULL },
    { "vertices", "Vertices", RT_EDIT_PARAM_INTEGER_LIST, 3,
      0.0, RT_EDIT_PARAM_NO_LIMIT, "count", 1, NULL, NULL, NULL }
};

static const struct rt_edit_param_desc bot_mode_params[] = {
    { "mode", "Mode", RT_EDIT_PARAM_ENUM, 0,
      RT_EDIT_PARAM_NO_LIMIT, RT_EDIT_PARAM_NO_LIMIT, "",
      4, bot_mode_labels, bot_mode_ids, NULL }
};

static const struct rt_edit_param_desc bot_orient_params[] = {
    { "orientation", "Orientation", RT_EDIT_PARAM_ENUM, 0,
      RT_EDIT_PARAM_NO_LIMIT, RT_EDIT_PARAM_NO_LIMIT, "",
      3, bot_orient_labels, bot_orient_ids, NULL }
};

static const struct rt_edit_param_desc bot_thick_params[] = {
    { "thickness", "Face Thickness", RT_EDIT_PARAM_SCALAR, 0,
      0.0, RT_EDIT_PARAM_NO_LIMIT, "length", 0, NULL, NULL, NULL }
};

static const struct rt_edit_param_desc bot_fmode_params[] = {
    { "flag", "Face Mode Flag (0=append, 1=whole)", RT_EDIT_PARAM_INTEGER, 0,
      0.0, 1.0, "", 0, NULL, NULL, NULL }
};

static const struct rt_edit_param_desc bot_flags_params[] = {
    { "flags", "Bot Flags", RT_EDIT_PARAM_INTEGER, 0,
      0.0, RT_EDIT_PARAM_NO_LIMIT, "", 0, NULL, NULL, NULL }
};

static const struct rt_edit_cmd_desc bot_cmds[] = {
    { ECMD_BOT_PICKV, RT_EDIT_CMD_NAME(ECMD_BOT_PICKV),       "Select Vertex",       "selection", 1, bot_pickv_params,  0, 10, NULL },
    { ECMD_BOT_PICKE, RT_EDIT_CMD_NAME(ECMD_BOT_PICKE),       "Select Edge",         "selection", 2, bot_picke_params,  0, 20, NULL },
    { ECMD_BOT_PICKT, RT_EDIT_CMD_NAME(ECMD_BOT_PICKT),       "Select Face",         "selection", 3, bot_pickt_params,  0, 30, NULL },
    { ECMD_BOT_MOVEV, RT_EDIT_CMD_NAME(ECMD_BOT_MOVEV),       "Move Vertex",         "movement",  1, bot_point_params,  1, 40, NULL },
    { ECMD_BOT_MOVEE, RT_EDIT_CMD_NAME(ECMD_BOT_MOVEE),       "Move Edge",           "movement",  1, bot_point_params,  1, 50, NULL },
    { ECMD_BOT_MOVET, RT_EDIT_CMD_NAME(ECMD_BOT_MOVET),       "Move Face",           "movement",  1, bot_point_params,  1, 60, NULL },
    { ECMD_BOT_MOVEV_LIST, RT_EDIT_CMD_NAME(ECMD_BOT_MOVEV_LIST),  "Move Vertex List",    "movement",  2, bot_delta_params,  1, 70, NULL },
    { ECMD_BOT_ESPLIT, RT_EDIT_CMD_NAME(ECMD_BOT_ESPLIT),      "Split Edge",          "topology",  0, NULL,              0, 80, NULL },
    { ECMD_BOT_FSPLIT, RT_EDIT_CMD_NAME(ECMD_BOT_FSPLIT),      "Split Face",          "topology",  0, NULL,              0, 90, NULL },
    { ECMD_BOT_FDEL, RT_EDIT_CMD_NAME(ECMD_BOT_FDEL),        "Delete Face",         "topology",  0, NULL,              0, 100, NULL },
    { ECMD_BOT_VERTEX_FUSE, RT_EDIT_CMD_NAME(ECMD_BOT_VERTEX_FUSE), "Fuse Vertices",       "topology",  0, NULL,              0, 110, NULL },
    { ECMD_BOT_FACE_FUSE, RT_EDIT_CMD_NAME(ECMD_BOT_FACE_FUSE),   "Fuse Faces",          "topology",  0, NULL,              0, 120, NULL },
    { ECMD_BOT_MODE, RT_EDIT_CMD_NAME(ECMD_BOT_MODE),        "Set Mode",            "properties",1, bot_mode_params,   1, 130, NULL },
    { ECMD_BOT_ORIENT, RT_EDIT_CMD_NAME(ECMD_BOT_ORIENT),      "Set Orientation",     "properties",1, bot_orient_params, 1, 140, NULL },
    { ECMD_BOT_THICK, RT_EDIT_CMD_NAME(ECMD_BOT_THICK),       "Set Face Thickness",  "properties",1, bot_thick_params,  1, 150, NULL },
    { ECMD_BOT_FMODE, RT_EDIT_CMD_NAME(ECMD_BOT_FMODE),       "Set Face Mode",       "properties",1, bot_fmode_params,  1, 160, NULL },
    { ECMD_BOT_FLAGS, RT_EDIT_CMD_NAME(ECMD_BOT_FLAGS),       "Set Flags",           "properties",1, bot_flags_params,  1, 170, NULL }
};

static const enum rt_edit_control_class bot_command_controls[] = {
    RT_EDIT_CONTROL_CUSTOM,
    RT_EDIT_CONTROL_CUSTOM,
    RT_EDIT_CONTROL_CUSTOM,
    RT_EDIT_CONTROL_CUSTOM,
    RT_EDIT_CONTROL_CUSTOM,
    RT_EDIT_CONTROL_CUSTOM,
    RT_EDIT_CONTROL_CUSTOM,
    RT_EDIT_CONTROL_CUSTOM,
    RT_EDIT_CONTROL_CUSTOM,
    RT_EDIT_CONTROL_CUSTOM,
    RT_EDIT_CONTROL_CUSTOM,
    RT_EDIT_CONTROL_CUSTOM,
    RT_EDIT_CONTROL_INHERIT,
    RT_EDIT_CONTROL_INHERIT,
    RT_EDIT_CONTROL_CUSTOM,
    RT_EDIT_CONTROL_CUSTOM,
    RT_EDIT_CONTROL_INHERIT
};
_Static_assert(sizeof(bot_command_controls) / sizeof(bot_command_controls[0]) ==
    sizeof(bot_cmds) / sizeof(bot_cmds[0]), "bot command controls");

static const enum rt_edit_param_semantic bot_index1_semantics[] = {
    RT_EDIT_SEMANTIC_INDEX
};
static const enum rt_edit_param_semantic bot_index2_semantics[] = {
    RT_EDIT_SEMANTIC_INDEX, RT_EDIT_SEMANTIC_INDEX
};
static const enum rt_edit_param_semantic bot_index3_semantics[] = {
    RT_EDIT_SEMANTIC_INDEX, RT_EDIT_SEMANTIC_INDEX,
    RT_EDIT_SEMANTIC_INDEX
};
static const enum rt_edit_param_semantic bot_position_semantics[] = {
    RT_EDIT_SEMANTIC_POSITION
};
static const enum rt_edit_param_semantic bot_delta_list_semantics[] = {
    RT_EDIT_SEMANTIC_DELTA, RT_EDIT_SEMANTIC_INDEX
};
static const enum rt_edit_param_semantic bot_property_semantics[] = {
    RT_EDIT_SEMANTIC_PROPERTY
};
static const enum rt_edit_param_semantic bot_distance_semantics[] = {
    RT_EDIT_SEMANTIC_DISTANCE
};

static const struct rt_edit_interaction_desc bot_interactions[] = {
    { RT_EDIT_SELECTION_VERTEX, RT_EDIT_COORDINATE_SCALAR,
      RT_EDIT_MANIPULATOR_INDEXED_SET, bot_index1_semantics, 1 },
    { RT_EDIT_SELECTION_EDGE, RT_EDIT_COORDINATE_SCALAR,
      RT_EDIT_MANIPULATOR_INDEXED_SET, bot_index2_semantics, 2 },
    { RT_EDIT_SELECTION_FACE, RT_EDIT_COORDINATE_SCALAR,
      RT_EDIT_MANIPULATOR_INDEXED_SET, bot_index3_semantics, 3 },
    { RT_EDIT_SELECTION_VERTEX, RT_EDIT_COORDINATE_OBJECT,
      RT_EDIT_MANIPULATOR_INDEXED_SET, bot_position_semantics, 1 },
    { RT_EDIT_SELECTION_EDGE, RT_EDIT_COORDINATE_OBJECT,
      RT_EDIT_MANIPULATOR_INDEXED_SET, bot_position_semantics, 1 },
    { RT_EDIT_SELECTION_FACE, RT_EDIT_COORDINATE_OBJECT,
      RT_EDIT_MANIPULATOR_INDEXED_SET, bot_position_semantics, 1 },
    { RT_EDIT_SELECTION_VERTEX, RT_EDIT_COORDINATE_OBJECT,
      RT_EDIT_MANIPULATOR_INDEXED_SET, bot_delta_list_semantics, 2 },
    { RT_EDIT_SELECTION_EDGE, RT_EDIT_COORDINATE_SCALAR,
      RT_EDIT_MANIPULATOR_INDEXED_SET, NULL, 0 },
    { RT_EDIT_SELECTION_FACE, RT_EDIT_COORDINATE_SCALAR,
      RT_EDIT_MANIPULATOR_INDEXED_SET, NULL, 0 },
    { RT_EDIT_SELECTION_FACE, RT_EDIT_COORDINATE_SCALAR,
      RT_EDIT_MANIPULATOR_INDEXED_SET, NULL, 0 },
    { RT_EDIT_SELECTION_VERTEX, RT_EDIT_COORDINATE_SCALAR,
      RT_EDIT_MANIPULATOR_INDEXED_SET, NULL, 0 },
    { RT_EDIT_SELECTION_FACE, RT_EDIT_COORDINATE_SCALAR,
      RT_EDIT_MANIPULATOR_INDEXED_SET, NULL, 0 },
    { RT_EDIT_SELECTION_PRIMITIVE, RT_EDIT_COORDINATE_SCALAR,
      RT_EDIT_MANIPULATOR_NONE, bot_property_semantics, 1 },
    { RT_EDIT_SELECTION_PRIMITIVE, RT_EDIT_COORDINATE_SCALAR,
      RT_EDIT_MANIPULATOR_NONE, bot_property_semantics, 1 },
    { RT_EDIT_SELECTION_FACE, RT_EDIT_COORDINATE_SCALAR,
      RT_EDIT_MANIPULATOR_NONE, bot_distance_semantics, 1 },
    { RT_EDIT_SELECTION_FACE, RT_EDIT_COORDINATE_SCALAR,
      RT_EDIT_MANIPULATOR_NONE, bot_property_semantics, 1 },
    { RT_EDIT_SELECTION_PRIMITIVE, RT_EDIT_COORDINATE_SCALAR,
      RT_EDIT_MANIPULATOR_NONE, bot_property_semantics, 1 }
};
_Static_assert(sizeof(bot_interactions) / sizeof(bot_interactions[0]) ==
    sizeof(bot_cmds) / sizeof(bot_cmds[0]), "bot command interactions");

static int
bot_parameter_bounds(struct rt_edit_param_bounds *bounds,
	const struct rt_edit *edit, int command_id, int parameter_index)
{
    if (!bounds || !edit || !edit->es_int.idb_ptr)
	return BRLCAD_ERROR;
    const struct rt_bot_internal *bot =
	(const struct rt_bot_internal *)edit->es_int.idb_ptr;
    RT_BOT_CK_MAGIC(bot);

    const int is_vertex_index =
	(command_id == ECMD_BOT_PICKV && parameter_index == 0) ||
	(command_id == ECMD_BOT_PICKE && parameter_index < 2) ||
	(command_id == ECMD_BOT_PICKT && parameter_index < 3) ||
	(command_id == ECMD_BOT_MOVEV_LIST && parameter_index == 1);
    if (!is_vertex_index)
	return BRLCAD_OK;
    if (!bot->num_vertices)
	return BRLCAD_ERROR;
    bounds->maximum = (fastf_t)(bot->num_vertices - 1);
    bounds->has_maximum = 1;
    return BRLCAD_OK;
}

static const struct rt_edit_prim_desc bot_prim_desc = {
    "bot", "BOT", 17, bot_cmds,
    0,                    /* nopt         */
    NULL,                 /* opts         */
    RT_EDIT_CONTROL_GENERATED,
    bot_command_controls,
    bot_interactions,
    bot_parameter_bounds
};

C_DECL const struct rt_edit_prim_desc *
rt_edit_bot_edit_desc(void)
{
    return &bot_prim_desc;
}


static int
bot_current_numbers(struct rt_edit *s, int cmd_id, fastf_t *vals)
{
    if (!s || !vals) return 0;

    struct rt_bot_edit *b = (struct rt_bot_edit *)s->ipe_ptr;
    struct rt_bot_internal *bot =
	(struct rt_bot_internal *)s->es_int.idb_ptr;
    RT_BOT_CK_MAGIC(bot);

    switch (cmd_id) {
	case ECMD_BOT_PICKV:
	    vals[0] = (fastf_t)b->bot_verts[0];
	    return 1;

	case ECMD_BOT_PICKE:
	    vals[0] = (fastf_t)b->bot_verts[0];
	    vals[1] = (fastf_t)b->bot_verts[1];
	    return 2;

	case ECMD_BOT_PICKT:
	    vals[0] = (fastf_t)b->bot_verts[0];
	    vals[1] = (fastf_t)b->bot_verts[1];
	    vals[2] = (fastf_t)b->bot_verts[2];
	    return 3;

	case ECMD_BOT_MOVEV:
	    if (b->bot_verts[0] < 0 ||
		    (size_t)b->bot_verts[0] >= bot->num_vertices)
		return 0;
	    VSCALE(vals, &bot->vertices[b->bot_verts[0] * 3], s->base2local);
	    return 3;

	case ECMD_BOT_MOVEE:
	    if (b->bot_verts[0] < 0 || b->bot_verts[1] < 0 ||
		    (size_t)b->bot_verts[0] >= bot->num_vertices ||
		    (size_t)b->bot_verts[1] >= bot->num_vertices)
		return 0;
	    /* Return midpoint of the edge */
	    VADD2SCALE(vals,
		    &bot->vertices[b->bot_verts[0] * 3],
		    &bot->vertices[b->bot_verts[1] * 3],
		    0.5 * s->base2local);
	    return 3;

	case ECMD_BOT_MOVET:
	    if (b->bot_verts[0] < 0 || b->bot_verts[1] < 0 || b->bot_verts[2] < 0 ||
		    (size_t)b->bot_verts[0] >= bot->num_vertices ||
		    (size_t)b->bot_verts[1] >= bot->num_vertices ||
		    (size_t)b->bot_verts[2] >= bot->num_vertices)
		return 0;
	    /* Return centroid of the face */
	    VADD3(vals,
		    &bot->vertices[b->bot_verts[0] * 3],
		    &bot->vertices[b->bot_verts[1] * 3],
		    &bot->vertices[b->bot_verts[2] * 3]);
	    VSCALE(vals, vals, s->base2local / 3.0);
	    return 3;

	case ECMD_BOT_MODE:
	    vals[0] = (fastf_t)bot->mode;
	    return 1;

	case ECMD_BOT_ORIENT:
	    vals[0] = (fastf_t)bot->orientation;
	    return 1;

	case ECMD_BOT_THICK: {
	    /* Return thickness of the selected face, or 0 if no face selected */
	    if (!bot->thickness || b->bot_verts[0] < 0 || b->bot_verts[1] < 0 ||
		    b->bot_verts[2] < 0) {
		vals[0] = 0.0;
		return 1;
	    }
	    for (size_t fi = 0; fi < bot->num_faces; fi++) {
		if (bot->faces[fi*3] == b->bot_verts[0] &&
			bot->faces[fi*3+1] == b->bot_verts[1] &&
			bot->faces[fi*3+2] == b->bot_verts[2]) {
		    vals[0] = bot->thickness[fi] * s->base2local;
		    return 1;
		}
	    }
	    vals[0] = 0.0;
	    return 1;
	}

	case ECMD_BOT_FMODE: {
	    if (!bot->face_mode || b->bot_verts[0] < 0 || b->bot_verts[1] < 0 ||
		    b->bot_verts[2] < 0) {
		vals[0] = 0.0;
		return 1;
	    }
	    for (size_t fi = 0; fi < bot->num_faces; fi++) {
		if (bot->faces[fi*3] == b->bot_verts[0] &&
			bot->faces[fi*3+1] == b->bot_verts[1] &&
			bot->faces[fi*3+2] == b->bot_verts[2]) {
		    vals[0] = BU_BITTEST(bot->face_mode, fi) ? 1.0 : 0.0;
		    return 1;
		}
	    }
	    vals[0] = 0.0;
	    return 1;
	}

	case ECMD_BOT_FLAGS:
	    vals[0] = (fastf_t)bot->bot_flags;
	    return 1;

	default:
	    return 0;
    }
}

static int
bot_repair_method_opt(struct bu_vls *msg, size_t argc, const char **argv,
	void *set_var)
{
    enum rt_bot_repair_method *method = (enum rt_bot_repair_method *)set_var;
    if (!argc || !argv || !argv[0] || !method)
	return -1;
    if (BU_STR_EQUAL(argv[0], "default")) {
	*method = RT_BOT_REPAIR_DEFAULT;
	return 0;
    }
    if (BU_STR_EQUAL(argv[0], "openvdb")) {
	*method = RT_BOT_REPAIR_OPENVDB;
	return 0;
    }
    if (msg)
	bu_vls_printf(msg, "Unknown BoT repair method: %s", argv[0]);
    return -1;
}

int
rt_edit_bot_repair(struct bu_vls *log_str, struct rt_db_internal *ip, const struct bn_tol *tol, int argc, const char **argv)
{
    struct rt_bot_internal *bot;
    struct rt_bot_repair_info settings = RT_BOT_REPAIR_INFO_INIT;
    (void)tol;
    
    RT_CK_DB_INTERNAL(ip);
    bot = (struct rt_bot_internal *)ip->idb_ptr;
    RT_BOT_CK_MAGIC(bot);

    if (bot->mode != RT_BOT_SOLID) {
        if (log_str) bu_vls_printf(log_str, "{\"status\":\"error\",\"message\":\"BoT must be solid for repair\"}");
        return -1;
    }

    struct bot_repair_args {
	int print_help;
	int options_json;
	struct rt_bot_repair_info settings;
    } args = {0, 0, settings};
    static const struct bu_arg_option options[] = {
	BU_ARG_FLAG("h", "help", struct bot_repair_args, print_help, "Print help"),
	BU_ARG_NUMBER_RANGE("p", "max-hole-percent", struct bot_repair_args,
	    settings.max_hole_area_percent, 1, 0.0, 1, 100.0, "percent",
	    "Maximum hole area as a percentage of mesh area"),
	BU_ARG_VALUE_VALIDATE("a", "max-hole-area", struct bot_repair_args,
	    settings.max_hole_area, BU_ARG_VALUE_NUMBER, bu_arg_nonnegative_number_validate, "area", "Maximum hole area in mm"),
	BU_ARG_OPTION_SHAPED(NULL, "method", "method", struct bot_repair_args,
	    settings.method, BU_ARG_VALUE_STRING, "default|openvdb",
	    "Select the repair backend", BU_ARG_REQUIRED, NULL,
	    bot_repair_method_opt),
	BU_ARG_VALUE_VALIDATE(NULL, "voxel-size", struct bot_repair_args,
	    settings.voxel_size, BU_ARG_VALUE_NUMBER,
	    bu_arg_nonnegative_number_validate, "size",
	    "OpenVDB voxel edge length in model units (default: auto)"),
	BU_ARG_FLAG(NULL, "options-json", struct bot_repair_args, options_json,
	    "Return JSON of supported options"),
	BU_ARG_OPTION_NULL
    };
    static const struct bu_arg_schema schema = {
	"bot repair", "Repair manifold BoT geometry", options, NULL,
	BU_ARG_PARSE_INTERSPERSED, BU_ARG_SCHEMA_CONSTRAINTS(NULL, NULL)
    };

    if (edit_repair_parse_options(log_str, argc, argv, &schema, &args) != BRLCAD_OK)
	return -1;
    settings = args.settings;

    if (args.options_json) {
        if (log_str) {
            bu_vls_printf(log_str, "{\"options\":[");
            bu_vls_printf(log_str, "{\"name\":\"max-hole-percent\",\"type\":\"float\",\"description\":\"Maximum hole area to repair (percentage of mesh surface area)\"},");
            bu_vls_printf(log_str, "{\"name\":\"max-hole-area\",\"type\":\"float\",\"description\":\"Maximum hole area to repair in mm (overrides max-hole-percent)\"},");
            bu_vls_printf(log_str, "{\"name\":\"method\",\"type\":\"string\",\"description\":\"Repair backend: default or openvdb\"},");
            bu_vls_printf(log_str, "{\"name\":\"voxel-size\",\"type\":\"float\",\"description\":\"OpenVDB voxel edge length in model units (non-positive selects automatic sizing)\"}");
            bu_vls_printf(log_str, "]}");
        }
        return 1;
    }

    if (args.print_help) {
        if (log_str) {
	    char *help = bu_arg_schema_help(&schema, NULL);
	    bu_vls_strcat(log_str, "{\"status\":\"help\",\"message\":");
	    bu_arg_json_string(log_str, help);
	    bu_vls_putc(log_str, '}');
	    if (help) bu_free(help, "BoT repair help");
        }
        return -1;
    }

    if (NEAR_EQUAL(settings.max_hole_area_percent, 100, VUNITIZE_TOL)) {
        settings.max_hole_area_percent = 0.0;
    }

    struct rt_bot_internal *obot = NULL;
    int rep_ret = rt_bot_repair(&obot, bot, &settings);

    if (rep_ret < 0) {
        if (log_str) bu_vls_printf(log_str, "{\"status\":\"error\",\"message\":\"Unable to repair BoT\"}");
        return -1;
    }

    if (rep_ret == 1 || obot == bot || !obot) {
        if (log_str) bu_vls_printf(log_str, "{\"status\":\"success\",\"message\":\"BoT is already manifold, no repair needed.\"}");
        return 0; 
    }

    /* Free the old bot internals, assign the new one */
    ip->idb_meth->ft_ifree(ip);
    ip->idb_ptr = (void *)obot;

    if (log_str) {
	bu_vls_printf(log_str, "{\"status\":\"success\",\"message\":\"Successfully repaired BoT%s",
	    settings.output_method == RT_BOT_REPAIR_OPENVDB ? " using OpenVDB" : "");
	if (settings.output_data_loss) {
	    bu_vls_printf(log_str, "; ");
	    if (settings.output_data_loss & RT_BOT_REPAIR_LOST_NORMALS)
		bu_vls_printf(log_str, "surface normals%s",
		    (settings.output_data_loss & RT_BOT_REPAIR_LOST_UVS) ? " and " : "");
	    if (settings.output_data_loss & RT_BOT_REPAIR_LOST_UVS)
		bu_vls_printf(log_str, "texture UVs");
	    bu_vls_printf(log_str, " were removed because repair changed the mesh topology");
	}
	bu_vls_printf(log_str, "\"}");
    }

    return 0;
}

C_DECL int
rt_edit_bot_get_values(struct rt_edit *s, int cmd_id,
	struct rt_edit_cmd_values *result)
{
    return edit_current_values_from_numbers(s, cmd_id, result,
	bot_current_numbers);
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
