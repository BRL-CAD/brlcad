/*                         E D A R B . C
 * BRL-CAD
 *
 * Copyright (c) 1985-2026 United States Government as represented by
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
/** @file primitives/edarb.c
 *
 */

#include "common.h"

#include <stdlib.h>
#include <math.h>
#include <string.h>

#include "vmath.h"
#include "bu/interrupt.h"
#include "bu/str.h"
#include "bg.h"
#include "rt/geom.h"
#include "rt/primitives/arb8.h"
#include "bu/arg.h"
#include "rt/db4.h"
#include "rt/edit.h"
#include "../edit_private.h"

#define EARB			4009
#define PTARB			4010
#define ECMD_ARB_MAIN_MENU	4011
#define ECMD_ARB_SPECIFIC_MENU	4012
#define ECMD_ARB_MOVE_FACE	4013
#define ECMD_ARB_SETUP_ROTFACE	4014
#define ECMD_ARB_ROTATE_FACE	4015
#define ECMD_ARB_MOVE_EDGE	4036
#define ECMD_ARB_SELECT_VERTEX	4037
#define ECMD_ARB_SELECT_EDGE	4038
#define ECMD_ARB_SELECT_FACE	4039

enum { ARB8_FACE_COUNT = 6, ARB8_VERTEX_COUNT = 8, ARB8_EDGE_COUNT = 12 };

/* ------------------------------------------------------------------ */
/* ft_edit_desc descriptor for the ARB8 primitive                     */
/* ------------------------------------------------------------------ */

/*
 * Parameter layout for the combined-index commands:
 *
 *   move_face / move_edge / move_vertex:
 *     e_para[0] = integer index (face 0-5, edge 0-11, or vertex 0-7)
 *     e_para[1..3] = X Y Z  (point in database local units)
 *     → total e_inpara = 4
 *
 *   rotate_face:
 *     e_para[0] = integer face index
 *     e_para[1] = integer fixed-vertex index (fixv)
 *     e_para[2..4] = Euler rotation angles (X Y Z, degrees)
 *     → total e_inpara = 5
 */
static const struct rt_edit_param_desc arb_move_face_params[] = {
    {
	"face",               /* name         */
	"Face Index",         /* label        */
	RT_EDIT_PARAM_INTEGER, /* type        */
	0,                    /* index        */
	0.0,                  /* range_min    */
	ARB8_FACE_COUNT - 1,  /* range_max    */
	NULL,                 /* units        */
	0, NULL, NULL,        /* enum (unused) */
	NULL                  /* prim_field   */
    },
    {
	"pt",                 /* name         */
	"Point X Y Z",        /* label        */
	RT_EDIT_PARAM_POINT,  /* type         */
	1,                    /* index        */
	RT_EDIT_PARAM_NO_LIMIT, /* range_min  */
	RT_EDIT_PARAM_NO_LIMIT, /* range_max  */
	"length",             /* units        */
	0, NULL, NULL,        /* enum (unused) */
	NULL                  /* prim_field   */
    }
};

static const struct rt_edit_param_desc arb_move_edge_params[] = {
    {
	"edge",               /* name         */
	"Edge Index",         /* label        */
	RT_EDIT_PARAM_INTEGER, /* type        */
	0,                    /* index        */
	0.0,                  /* range_min    */
	11.0,                 /* range_max    */
	NULL,                 /* units        */
	0, NULL, NULL,        /* enum (unused) */
	NULL                  /* prim_field   */
    },
    {
	"pt",                 /* name         */
	"Endpoint X Y Z",     /* label        */
	RT_EDIT_PARAM_POINT,  /* type         */
	1,                    /* index        */
	RT_EDIT_PARAM_NO_LIMIT, /* range_min  */
	RT_EDIT_PARAM_NO_LIMIT, /* range_max  */
	"length",             /* units        */
	0, NULL, NULL,        /* enum (unused) */
	NULL                  /* prim_field   */
    }
};

static const struct rt_edit_param_desc arb_move_vertex_params[] = {
    {
	"vtx",                /* name         */
	"Vertex Index",       /* label        */
	RT_EDIT_PARAM_INTEGER, /* type        */
	0,                    /* index        */
	0.0,                  /* range_min    */
	7.0,                  /* range_max    */
	NULL,                 /* units        */
	0, NULL, NULL,        /* enum (unused) */
	NULL                  /* prim_field   */
    },
    {
	"pt",                 /* name         */
	"New Position X Y Z", /* label        */
	RT_EDIT_PARAM_POINT,  /* type         */
	1,                    /* index        */
	RT_EDIT_PARAM_NO_LIMIT, /* range_min  */
	RT_EDIT_PARAM_NO_LIMIT, /* range_max  */
	"length",             /* units        */
	0, NULL, NULL,        /* enum (unused) */
	NULL                  /* prim_field   */
    }
};

static const struct rt_edit_param_desc arb_rotate_face_params[] = {
    {
	"face",               /* name         */
	"Face Index",         /* label        */
	RT_EDIT_PARAM_INTEGER, /* type        */
	0,                    /* index        */
	0.0,                  /* range_min    */
	ARB8_FACE_COUNT - 1,  /* range_max    */
	NULL,                 /* units        */
	0, NULL, NULL,        /* enum (unused) */
	NULL                  /* prim_field   */
    },
    {
	"fixv",               /* name         */
	"Fixed Vertex Index", /* label        */
	RT_EDIT_PARAM_INTEGER, /* type        */
	1,                    /* index        */
	0.0,                  /* range_min    */
	ARB8_VERTEX_COUNT - 1, /* range_max  */
	NULL,                 /* units        */
	0, NULL, NULL,        /* enum (unused) */
	NULL                  /* prim_field   */
    },
    {
	"rot",                /* name         */
	"Euler Angles X Y Z", /* label        */
	RT_EDIT_PARAM_VECTOR, /* type         */
	2,                    /* index        */
	RT_EDIT_PARAM_NO_LIMIT, /* range_min  */
	RT_EDIT_PARAM_NO_LIMIT, /* range_max  */
	"degrees",            /* units        */
	0, NULL, NULL,        /* enum (unused) */
	NULL                  /* prim_field   */
    }
};

static const struct rt_edit_param_desc arb_select_vertex_params[] = {
    { "vtx", "Vertex Index", RT_EDIT_PARAM_INTEGER, 0,
      0.0, ARB8_VERTEX_COUNT - 1, NULL, 0, NULL, NULL, NULL }
};

static const struct rt_edit_param_desc arb_select_edge_params[] = {
    { "edge", "Edge Index", RT_EDIT_PARAM_INTEGER, 0,
      0.0, ARB8_EDGE_COUNT - 1, NULL, 0, NULL, NULL, NULL }
};

static const struct rt_edit_param_desc arb_select_face_params[] = {
    { "face", "Face Index", RT_EDIT_PARAM_INTEGER, 0,
      0.0, ARB8_FACE_COUNT - 1, NULL, 0, NULL, NULL, NULL }
};

static const struct rt_edit_cmd_desc arb_cmds[] = {
    {
	ECMD_ARB_SELECT_VERTEX, RT_EDIT_CMD_NAME(ECMD_ARB_SELECT_VERTEX),
	"Select Vertex", "selection", 1, arb_select_vertex_params,
	1, 1, "arb8,arb7,arb6,arb5,arb4"
    },
    {
	ECMD_ARB_SELECT_EDGE, RT_EDIT_CMD_NAME(ECMD_ARB_SELECT_EDGE),
	"Select Edge", "selection", 1, arb_select_edge_params,
	1, 2, "arb8,arb7,arb6,arb5"
    },
    {
	ECMD_ARB_SELECT_FACE, RT_EDIT_CMD_NAME(ECMD_ARB_SELECT_FACE),
	"Select Face", "selection", 1, arb_select_face_params,
	1, 3, "arb8,arb7,arb6,arb5,arb4"
    },
    {
	ECMD_ARB_MOVE_FACE,   /* cmd_id       */
	RT_EDIT_CMD_NAME(ECMD_ARB_MOVE_FACE),   /* name       */
	"Move Face",          /* label        */
	"geometry",           /* category     */
	2,                    /* nparam       */
	arb_move_face_params, /* params       */
	1,                    /* interactive  */
	10                    /* display_order */,
	"arb8,arb7,arb6,arb5,arb4" /* req_types */
    },
    {
	EARB,                 /* cmd_id       */
	"ECMD_ARB_MOVE_EDGE", /* name         */
	"Move Edge",          /* label        */
	"geometry",           /* category     */
	2,                    /* nparam       */
	arb_move_edge_params, /* params       */
	1,                    /* interactive  */
	20                    /* display_order */,
	"arb8,arb7,arb6,arb5" /* req_types */
    },
    {
	PTARB,                /* cmd_id       */
	"ECMD_ARB_MOVE_VERTEX", /* name       */
	"Move Vertex",        /* label        */
	"geometry",           /* category     */
	2,                    /* nparam       */
	arb_move_vertex_params, /* params     */
	1,                    /* interactive  */
	30                    /* display_order */,
	"arb7,arb6,arb5,arb4" /* req_types */
    },
    {
	ECMD_ARB_ROTATE_FACE, /* cmd_id       */
	RT_EDIT_CMD_NAME(ECMD_ARB_ROTATE_FACE), /* name       */
	"Rotate Face",        /* label        */
	"geometry",           /* category     */
	3,                    /* nparam       */
	arb_rotate_face_params, /* params     */
	1,                    /* interactive  */
	40                    /* display_order */,
	"arb8,arb7,arb6,arb5,arb4" /* req_types */
    }
};

static const struct rt_edit_opt_desc arb_opts[] = {
    {
	"type",               /* name         */
	"Geometry Type",      /* label        */
	"Force treatment as a specific arb type (arb4-arb8)", /* desc */
	RT_EDIT_PARAM_STRING  /* type         */
    }
};

static const enum rt_edit_param_semantic arb_move_semantics[] = {
    RT_EDIT_SEMANTIC_INDEX, RT_EDIT_SEMANTIC_POSITION
};
static const enum rt_edit_param_semantic arb_index_semantics[] = {
    RT_EDIT_SEMANTIC_INDEX
};
static const enum rt_edit_param_semantic arb_rotate_semantics[] = {
    RT_EDIT_SEMANTIC_INDEX, RT_EDIT_SEMANTIC_INDEX,
    RT_EDIT_SEMANTIC_ANGLE
};

static const struct rt_edit_interaction_desc arb_interactions[] = {
    { RT_EDIT_SELECTION_VERTEX, RT_EDIT_COORDINATE_SCALAR,
      RT_EDIT_MANIPULATOR_INDEXED_SET, arb_index_semantics, 1 },
    { RT_EDIT_SELECTION_EDGE, RT_EDIT_COORDINATE_SCALAR,
      RT_EDIT_MANIPULATOR_INDEXED_SET, arb_index_semantics, 1 },
    { RT_EDIT_SELECTION_FACE, RT_EDIT_COORDINATE_SCALAR,
      RT_EDIT_MANIPULATOR_INDEXED_SET, arb_index_semantics, 1 },
    { RT_EDIT_SELECTION_FACE, RT_EDIT_COORDINATE_OBJECT,
      RT_EDIT_MANIPULATOR_INDEXED_SET, arb_move_semantics, 2 },
    { RT_EDIT_SELECTION_EDGE, RT_EDIT_COORDINATE_OBJECT,
      RT_EDIT_MANIPULATOR_INDEXED_SET, arb_move_semantics, 2 },
    { RT_EDIT_SELECTION_VERTEX, RT_EDIT_COORDINATE_OBJECT,
      RT_EDIT_MANIPULATOR_INDEXED_SET, arb_move_semantics, 2 },
    { RT_EDIT_SELECTION_FACE, RT_EDIT_COORDINATE_OBJECT,
      RT_EDIT_MANIPULATOR_ROTATION_RING, arb_rotate_semantics, 3 }
};
_Static_assert(sizeof(arb_interactions) / sizeof(arb_interactions[0]) ==
    sizeof(arb_cmds) / sizeof(arb_cmds[0]), "arb command interactions");

static int
arb_parameter_bounds(struct rt_edit_param_bounds *bounds,
	const struct rt_edit *edit, int command_id, int parameter_index)
{
    if (!bounds || !edit)
	return BRLCAD_ERROR;
    struct rt_arb_edit_topology topology;
    if (rt_arb_edit_topology_get(&topology, &edit->es_int, edit->tol) !=
	    BRLCAD_OK)
	return BRLCAD_ERROR;

    enum rt_edit_selection_domain domain = RT_EDIT_SELECTION_NONE;
    if ((command_id == ECMD_ARB_SELECT_VERTEX && parameter_index == 0) ||
	(command_id == PTARB && parameter_index == 0) ||
	(command_id == ECMD_ARB_ROTATE_FACE && parameter_index == 1))
	domain = RT_EDIT_SELECTION_VERTEX;
    else if ((command_id == ECMD_ARB_SELECT_EDGE && parameter_index == 0) ||
	(command_id == EARB && parameter_index == 0))
	domain = RT_EDIT_SELECTION_EDGE;
    else if ((command_id == ECMD_ARB_SELECT_FACE && parameter_index == 0) ||
	(command_id == ECMD_ARB_MOVE_FACE && parameter_index == 0) ||
	(command_id == ECMD_ARB_ROTATE_FACE && parameter_index == 0))
	domain = RT_EDIT_SELECTION_FACE;
    if (domain == RT_EDIT_SELECTION_NONE)
	return BRLCAD_OK;

    int maximum = -1;
    if (domain == RT_EDIT_SELECTION_VERTEX) {
	for (int i = 0; i < topology.vertex_count; i++) {
	    if (topology.vertices[i].edit_index > maximum)
		maximum = topology.vertices[i].edit_index;
	}
    } else if (domain == RT_EDIT_SELECTION_EDGE) {
	for (int i = 0; i < topology.edge_count; i++) {
	    if (topology.edges[i].edit_index > maximum)
		maximum = topology.edges[i].edit_index;
	}
    } else {
	for (int i = 0; i < topology.face_count; i++) {
	    if (topology.faces[i].edit_index > maximum)
		maximum = topology.faces[i].edit_index;
	}
    }
    if (maximum < 0)
	return BRLCAD_ERROR;
    bounds->maximum = maximum;
    bounds->has_maximum = 1;
    return BRLCAD_OK;
}

static const struct rt_edit_prim_desc arb_prim_desc = {
    "arb8",               /* prim_type    */
    "ARB",                /* prim_label   */
    7,                    /* ncmd         */
    arb_cmds,             /* cmds         */
    1,                    /* nopt         */
    arb_opts,             /* opts         */
    RT_EDIT_CONTROL_CUSTOM,
    NULL,
    arb_interactions,
    arb_parameter_bounds
};

C_DECL const struct rt_edit_prim_desc *
rt_edit_arb_edit_desc(void)
{
    return &arb_prim_desc;
}

static int arb_point_edit_vertex(int arb_type, int edit_menu);

static int
arb_topology_has_index(const struct rt_arb_edit_topology *topology,
	int command_id, int index)
{
    if (!topology || index < 0)
	return 0;
    if (command_id == ECMD_ARB_SELECT_VERTEX) {
	for (int i = 0; i < topology->vertex_count; i++)
	    if (topology->vertices[i].edit_index == index)
		return 1;
    } else if (command_id == ECMD_ARB_SELECT_EDGE) {
	for (int i = 0; i < topology->edge_count; i++)
	    if (topology->edges[i].edit_index == index)
		return 1;
    } else if (command_id == ECMD_ARB_SELECT_FACE) {
	for (int i = 0; i < topology->face_count; i++)
	    if (topology->faces[i].edit_index == index)
		return 1;
    }
    return 0;
}

C_DECL int
rt_edit_arb_get_values(struct rt_edit *s, int command_id,
	struct rt_edit_cmd_values *result)
{
    if (!s || !result || !s->es_int.idb_ptr || !s->ipe_ptr)
	return RT_EDIT_VALUE_ERROR;
    struct rt_arb_internal *arb =
	(struct rt_arb_internal *)s->es_int.idb_ptr;
    struct rt_arb8_edit *edit = (struct rt_arb8_edit *)s->ipe_ptr;
    RT_ARB_CK_MAGIC(arb);

    struct rt_arb_edit_topology topology;
    if (rt_arb_edit_topology_get(&topology, &s->es_int, s->tol) !=
	    BRLCAD_OK)
	return RT_EDIT_VALUE_ERROR;

    int index = edit->edit_menu;
    if (command_id == ECMD_ARB_SELECT_VERTEX ||
	command_id == ECMD_ARB_SELECT_EDGE ||
	command_id == ECMD_ARB_SELECT_FACE) {
	if (s->edit_flag != command_id ||
	    !arb_topology_has_index(&topology, command_id, index))
	    return RT_EDIT_VALUE_UNAVAILABLE;
	return rt_edit_cmd_values_set_value(result, 0, index) == BRLCAD_OK ?
	    RT_EDIT_VALUE_OK : RT_EDIT_VALUE_ERROR;
    }

    point_t anchor = VINIT_ZERO;
    if (command_id == PTARB) {
	const int vertex = arb_point_edit_vertex(topology.arb_type, index);
	if (vertex >= 0)
	    index = vertex;
	if (!arb_topology_has_index(&topology, ECMD_ARB_SELECT_VERTEX, index))
	    return RT_EDIT_VALUE_UNAVAILABLE;
	VMOVE(anchor, arb->pt[index]);
    } else if (command_id == EARB) {
	int found = 0;
	for (int i = 0; i < topology.edge_count; i++) {
	    const struct rt_arb_edit_edge *edge = &topology.edges[i];
	    if (edge->edit_index != index)
		continue;
	    const int vertex0 = topology.vertices[edge->vertices[0]].edit_index;
	    const int vertex1 = topology.vertices[edge->vertices[1]].edit_index;
	    VADD2(anchor, arb->pt[vertex0], arb->pt[vertex1]);
	    VSCALE(anchor, anchor, 0.5);
	    found = 1;
	    break;
	}
	if (!found)
	    return RT_EDIT_VALUE_UNAVAILABLE;
    } else if (command_id == ECMD_ARB_MOVE_FACE ||
	command_id == ECMD_ARB_ROTATE_FACE) {
	int found = 0;
	for (int i = 0; i < topology.face_count; i++) {
	    const struct rt_arb_edit_face *face = &topology.faces[i];
	    if (face->edit_index != index)
		continue;
	    for (int vertex = 0; vertex < face->vertex_count; vertex++) {
		const int storage =
		    topology.vertices[face->vertices[vertex]].edit_index;
		VADD2(anchor, anchor, arb->pt[storage]);
	    }
	    VSCALE(anchor, anchor, 1.0 / (fastf_t)face->vertex_count);
	    found = 1;
	    break;
	}
	if (!found)
	    return RT_EDIT_VALUE_UNAVAILABLE;
    } else {
	return RT_EDIT_VALUE_UNAVAILABLE;
    }

    if (rt_edit_cmd_values_set_value(result, 0, index) != BRLCAD_OK)
	return RT_EDIT_VALUE_ERROR;
    if (command_id == ECMD_ARB_ROTATE_FACE) {
	if (!arb_topology_has_index(&topology, ECMD_ARB_SELECT_VERTEX,
		edit->fixv) ||
	    rt_edit_cmd_values_set_value(result, 1, edit->fixv) != BRLCAD_OK ||
	    rt_edit_cmd_values_set_value(result, 2, 0.0) != BRLCAD_OK ||
	    rt_edit_cmd_values_set_value(result, 3, 0.0) != BRLCAD_OK ||
	    rt_edit_cmd_values_set_value(result, 4, 0.0) != BRLCAD_OK)
	    return RT_EDIT_VALUE_UNAVAILABLE;
	return RT_EDIT_VALUE_OK;
    }
    if (rt_edit_cmd_values_set_value(result, 1,
	    anchor[X] * s->base2local) != BRLCAD_OK ||
	rt_edit_cmd_values_set_value(result, 2,
	    anchor[Y] * s->base2local) != BRLCAD_OK ||
	rt_edit_cmd_values_set_value(result, 3,
	    anchor[Z] * s->base2local) != BRLCAD_OK)
	return RT_EDIT_VALUE_ERROR;
    return RT_EDIT_VALUE_OK;
}

C_DECL void *
rt_edit_arb_prim_edit_create(struct rt_edit *UNUSED(s))
{
    struct rt_arb8_edit *a;
    BU_GET(a, struct rt_arb8_edit);
    a->newedge = 0;
    return (void *)a;
}

C_DECL void
rt_edit_arb_prim_edit_destroy(void *ptr)
{
    struct rt_arb8_edit *a = (struct rt_arb8_edit *)ptr;
    if (!a)
	return;
    BU_PUT(a, struct rt_arb8_edit);
}

C_DECL void
rt_edit_arb_set_edit_mode(struct rt_edit *UNUSED(s), int UNUSED(mode))
{
    /* ARB8 uses its own per-type sub-menus (arb8_edge, arb8_mv_face, etc.)
     * that directly set edit_flag and edit_menu via their own handlers.
     * The generic ft_set_edit_mode entry point is intentionally empty here:
     * mode selection for ARB8 goes through the nested menu hierarchy rather
     * than through this single callback. */
}

static void
arb8_edge(struct rt_edit *s, int arg, int UNUSED(a), int UNUSED(b), void *UNUSED(data))
{
    struct rt_arb8_edit *aint = (struct rt_arb8_edit *)s->ipe_ptr;
    aint->edit_menu = arg;
    rt_edit_set_edflag(s, EARB);
    s->edit_mode = RT_PARAMS_EDIT_TRANS;
    if (arg == 12) {
	rt_edit_set_edflag(s, ECMD_ARB_MAIN_MENU);
	rt_edit_process(s);
    }
    bu_clbk_t f = NULL;
    void *d = NULL;
    int flag = 1;
    rt_edit_map_clbk_get(&f, &d, s->m, ECMD_EAXES_POS, BU_CLBK_DURING);
    if (f)
	(*f)(0, NULL, d, &flag);
}

struct rt_edit_menu_item edge8_menu[] = {
    { "ARB8 EDGES", NULL, 0 },
    { "Move Edge 12", arb8_edge, 0 },
    { "Move Edge 23", arb8_edge, 1 },
    { "Move Edge 34", arb8_edge, 2 },
    { "Move Edge 14", arb8_edge, 3 },
    { "Move Edge 15", arb8_edge, 4 },
    { "Move Edge 26", arb8_edge, 5 },
    { "Move Edge 56", arb8_edge, 6 },
    { "Move Edge 67", arb8_edge, 7 },
    { "Move Edge 78", arb8_edge, 8 },
    { "Move Edge 58", arb8_edge, 9 },
    { "Move Edge 37", arb8_edge, 10 },
    { "Move Edge 48", arb8_edge, 11 },
    { "RETURN",       arb8_edge, 12 },
    { "", NULL, 0 }
};


static void
arb7_edge(struct rt_edit *s, int arg, int UNUSED(a), int UNUSED(b), void *UNUSED(data))
{
    struct rt_arb8_edit *aint = (struct rt_arb8_edit *)s->ipe_ptr;
    aint->edit_menu = arg;
    rt_edit_set_edflag(s, EARB);
    if (arg == 11) {
	/* move point 5 */
	rt_edit_set_edflag(s, PTARB);
	/* keep edit_menu = 11 (menu-arg) so rt_arb_edit dispatch fires */
    }
    s->edit_mode = RT_PARAMS_EDIT_TRANS;
    if (arg == 12) {
	rt_edit_set_edflag(s, ECMD_ARB_MAIN_MENU);
	rt_edit_process(s);
    }
    bu_clbk_t f = NULL;
    void *d = NULL;
    int flag = 1;
    rt_edit_map_clbk_get(&f, &d, s->m, ECMD_EAXES_POS, BU_CLBK_DURING);
    if (f)
	(*f)(0, NULL, d, &flag);
}
struct rt_edit_menu_item edge7_menu[] = {
    { "ARB7 EDGES", NULL, 0 },
    { "Move Edge 12", arb7_edge, 0 },
    { "Move Edge 23", arb7_edge, 1 },
    { "Move Edge 34", arb7_edge, 2 },
    { "Move Edge 14", arb7_edge, 3 },
    { "Move Edge 15", arb7_edge, 4 },
    { "Move Edge 26", arb7_edge, 5 },
    { "Move Edge 56", arb7_edge, 6 },
    { "Move Edge 67", arb7_edge, 7 },
    { "Move Edge 37", arb7_edge, 8 },
    { "Move Edge 57", arb7_edge, 9 },
    { "Move Edge 45", arb7_edge, 10 },
    { "Move Point 5", arb7_edge, 11 },
    { "RETURN",       arb7_edge, 12 },
    { "", NULL, 0 }
};

static void
arb6_edge(struct rt_edit *s, int arg, int UNUSED(a), int UNUSED(b), void *UNUSED(data))
{
    struct rt_arb8_edit *aint = (struct rt_arb8_edit *)s->ipe_ptr;
    aint->edit_menu = arg;
    rt_edit_set_edflag(s, EARB);
    if (arg == 8) {
	/* move point 5 */
	rt_edit_set_edflag(s, PTARB);
	/* keep edit_menu = 8 (menu-arg) so rt_arb_edit dispatch fires */
    }
    if (arg == 9) {
	/* move point 6 */
	rt_edit_set_edflag(s, PTARB);
	/* keep edit_menu = 9 (menu-arg) so rt_arb_edit dispatch fires */
    }
    s->edit_mode = RT_PARAMS_EDIT_TRANS;
    if (arg == 10) {
	rt_edit_set_edflag(s, ECMD_ARB_MAIN_MENU);
	rt_edit_process(s);
    }
    bu_clbk_t f = NULL;
    void *d = NULL;
    int flag = 1;
    rt_edit_map_clbk_get(&f, &d, s->m, ECMD_EAXES_POS, BU_CLBK_DURING);
    if (f)
	(*f)(0, NULL, d, &flag);
}
struct rt_edit_menu_item edge6_menu[] = {
    { "ARB6 EDGES", NULL, 0 },
    { "Move Edge 12", arb6_edge, 0 },
    { "Move Edge 23", arb6_edge, 1 },
    { "Move Edge 34", arb6_edge, 2 },
    { "Move Edge 14", arb6_edge, 3 },
    { "Move Edge 15", arb6_edge, 4 },
    { "Move Edge 25", arb6_edge, 5 },
    { "Move Edge 36", arb6_edge, 6 },
    { "Move Edge 46", arb6_edge, 7 },
    { "Move Point 5", arb6_edge, 8 },
    { "Move Point 6", arb6_edge, 9 },
    { "RETURN",       arb6_edge, 10 },
    { "", NULL, 0 }
};

static void
arb5_edge(struct rt_edit *s, int arg, int UNUSED(a), int UNUSED(b), void *UNUSED(data))
{
    struct rt_arb8_edit *aint = (struct rt_arb8_edit *)s->ipe_ptr;
    aint->edit_menu = arg;
    rt_edit_set_edflag(s, EARB);
    if (arg == 8) {
	/* move point 5 */
	rt_edit_set_edflag(s, PTARB);
	/* keep edit_menu = 8 (menu-arg) so rt_arb_edit dispatch fires */
    }
    s->edit_mode = RT_PARAMS_EDIT_TRANS;
    if (arg == 9) {
	rt_edit_set_edflag(s, ECMD_ARB_MAIN_MENU);
	rt_edit_process(s);
    }

    bu_clbk_t f = NULL;
    void *d = NULL;
    int flag = 1;
    rt_edit_map_clbk_get(&f, &d, s->m, ECMD_EAXES_POS, BU_CLBK_DURING);
    if (f)
	(*f)(0, NULL, d, &flag);
}
struct rt_edit_menu_item edge5_menu[] = {
    { "ARB5 EDGES", NULL, 0 },
    { "Move Edge 12", arb5_edge, 0 },
    { "Move Edge 23", arb5_edge, 1 },
    { "Move Edge 34", arb5_edge, 2 },
    { "Move Edge 14", arb5_edge, 3 },
    { "Move Edge 15", arb5_edge, 4 },
    { "Move Edge 25", arb5_edge, 5 },
    { "Move Edge 35", arb5_edge, 6 },
    { "Move Edge 45", arb5_edge, 7 },
    { "Move Point 5", arb5_edge, 8 },
    { "RETURN",       arb5_edge, 9 },
    { "", NULL, 0 }
};

static void
arb4_point(struct rt_edit *s, int arg, int UNUSED(a), int UNUSED(b), void *UNUSED(data))
{
    struct rt_arb8_edit *aint = (struct rt_arb8_edit *)s->ipe_ptr;
    aint->edit_menu = arg;
    rt_edit_set_edflag(s, PTARB);
    s->edit_mode = RT_PARAMS_EDIT_TRANS;
    if (arg == 5) {
	rt_edit_set_edflag(s, ECMD_ARB_MAIN_MENU);
	rt_edit_process(s);
    }

    bu_clbk_t f = NULL;
    void *d = NULL;
    int flag = 1;
    rt_edit_map_clbk_get(&f, &d, s->m, ECMD_EAXES_POS, BU_CLBK_DURING);
    if (f)
	(*f)(0, NULL, d, &flag);
}
struct rt_edit_menu_item point4_menu[] = {
    { "ARB4 POINTS", NULL, 0 },
    { "Move Point 1", arb4_point, 0 },
    { "Move Point 2", arb4_point, 1 },
    { "Move Point 3", arb4_point, 2 },
    { "Move Point 4", arb4_point, 4 },
    { "RETURN",       arb4_point, 5 },
    { "", NULL, 0 }
};

static void
arb8_mv_face(struct rt_edit *s, int arg, int UNUSED(a), int UNUSED(b), void *UNUSED(data))
{
    struct rt_arb8_edit *aint = (struct rt_arb8_edit *)s->ipe_ptr;
    aint->edit_menu = arg - 1;
    rt_edit_set_edflag(s, ECMD_ARB_MOVE_FACE);
    s->edit_mode = RT_PARAMS_EDIT_TRANS;
    if (arg == 7) {
	rt_edit_set_edflag(s, ECMD_ARB_MAIN_MENU);
	rt_edit_process(s);
    }

    bu_clbk_t f = NULL;
    void *d = NULL;
    int flag = 1;
    rt_edit_map_clbk_get(&f, &d, s->m, ECMD_EAXES_POS, BU_CLBK_DURING);
    if (f)
	(*f)(0, NULL, d, &flag);
}
struct rt_edit_menu_item mv8_menu[] = {
    { "ARB8 FACES", NULL, 0 },
    { "Move Face 1234", arb8_mv_face, 1 },
    { "Move Face 5678", arb8_mv_face, 2 },
    { "Move Face 1584", arb8_mv_face, 3 },
    { "Move Face 2376", arb8_mv_face, 4 },
    { "Move Face 1265", arb8_mv_face, 5 },
    { "Move Face 4378", arb8_mv_face, 6 },
    { "RETURN",         arb8_mv_face, 7 },
    { "", NULL, 0 }
};

static void
arb7_mv_face(struct rt_edit *s, int arg, int UNUSED(a), int UNUSED(b), void *UNUSED(data))
{
    struct rt_arb8_edit *aint = (struct rt_arb8_edit *)s->ipe_ptr;
    aint->edit_menu = arg - 1;
    rt_edit_set_edflag(s, ECMD_ARB_MOVE_FACE);
    s->edit_mode = RT_PARAMS_EDIT_TRANS;
    if (arg == 7) {
	rt_edit_set_edflag(s, ECMD_ARB_MAIN_MENU);
	rt_edit_process(s);
    }

    bu_clbk_t f = NULL;
    void *d = NULL;
    int flag = 1;
    rt_edit_map_clbk_get(&f, &d, s->m, ECMD_EAXES_POS, BU_CLBK_DURING);
    if (f)
	(*f)(0, NULL, d, &flag);
}
struct rt_edit_menu_item mv7_menu[] = {
    { "ARB7 FACES", NULL, 0 },
    { "Move Face 1234", arb7_mv_face, 1 },
    { "Move Face 2376", arb7_mv_face, 4 },
    { "RETURN",         arb7_mv_face, 7 },
    { "", NULL, 0 }
};

static void
arb6_mv_face(struct rt_edit *s, int arg, int UNUSED(a), int UNUSED(b), void *UNUSED(data))
{
    struct rt_arb8_edit *aint = (struct rt_arb8_edit *)s->ipe_ptr;
    aint->edit_menu = arg - 1;
    rt_edit_set_edflag(s, ECMD_ARB_MOVE_FACE);
    s->edit_mode = RT_PARAMS_EDIT_TRANS;
    if (arg == 6) {
	rt_edit_set_edflag(s, ECMD_ARB_MAIN_MENU);
	rt_edit_process(s);
    }

    bu_clbk_t f = NULL;
    void *d = NULL;
    int flag = 1;
    rt_edit_map_clbk_get(&f, &d, s->m, ECMD_EAXES_POS, BU_CLBK_DURING);
    if (f)
	(*f)(0, NULL, d, &flag);
}
struct rt_edit_menu_item mv6_menu[] = {
    { "ARB6 FACES", NULL, 0 },
    { "Move Face 1234", arb6_mv_face, 1 },
    { "Move Face 2365", arb6_mv_face, 2 },
    { "Move Face 1564", arb6_mv_face, 3 },
    { "Move Face 125", arb6_mv_face, 4 },
    { "Move Face 346", arb6_mv_face, 5 },
    { "RETURN",         arb6_mv_face, 6 },
    { "", NULL, 0 }
};

static void
arb5_mv_face(struct rt_edit *s, int arg, int UNUSED(a), int UNUSED(b), void *UNUSED(data))
{
    struct rt_arb8_edit *aint = (struct rt_arb8_edit *)s->ipe_ptr;
    aint->edit_menu = arg - 1;
    rt_edit_set_edflag(s, ECMD_ARB_MOVE_FACE);
    s->edit_mode = RT_PARAMS_EDIT_TRANS;
    if (arg == 6) {
	rt_edit_set_edflag(s, ECMD_ARB_MAIN_MENU);
	rt_edit_process(s);
    }

    bu_clbk_t f = NULL;
    void *d = NULL;
    int flag = 1;
    rt_edit_map_clbk_get(&f, &d, s->m, ECMD_EAXES_POS, BU_CLBK_DURING);
    if (f)
	(*f)(0, NULL, d, &flag);
}
struct rt_edit_menu_item mv5_menu[] = {
    { "ARB5 FACES", NULL, 0 },
    { "Move Face 1234", arb5_mv_face, 1 },
    { "Move Face 125", arb5_mv_face, 2 },
    { "Move Face 235", arb5_mv_face, 3 },
    { "Move Face 345", arb5_mv_face, 4 },
    { "Move Face 145", arb5_mv_face, 5 },
    { "RETURN",         arb5_mv_face, 6 },
    { "", NULL, 0 }
};

static void
arb4_mv_face(struct rt_edit *s, int arg, int UNUSED(a), int UNUSED(b), void *UNUSED(data))
{
    struct rt_arb8_edit *aint = (struct rt_arb8_edit *)s->ipe_ptr;
    aint->edit_menu = arg - 1;
    rt_edit_set_edflag(s, ECMD_ARB_MOVE_FACE);
    s->edit_mode = RT_PARAMS_EDIT_TRANS;
    if (arg == 5) {
	rt_edit_set_edflag(s, ECMD_ARB_MAIN_MENU);
	rt_edit_process(s);
    }

    bu_clbk_t f = NULL;
    void *d = NULL;
    int flag = 1;
    rt_edit_map_clbk_get(&f, &d, s->m, ECMD_EAXES_POS, BU_CLBK_DURING);
    if (f)
	(*f)(0, NULL, d, &flag);
}
struct rt_edit_menu_item mv4_menu[] = {
    { "ARB4 FACES", NULL, 0 },
    { "Move Face 123", arb4_mv_face, 1 },
    { "Move Face 124", arb4_mv_face, 2 },
    { "Move Face 234", arb4_mv_face, 3 },
    { "Move Face 134", arb4_mv_face, 4 },
    { "RETURN",         arb4_mv_face, 5 },
    { "", NULL, 0 }
};

static void
arb8_rot_face(struct rt_edit *s, int arg, int UNUSED(a), int UNUSED(b), void *UNUSED(data))
{
    struct rt_arb8_edit *aint = (struct rt_arb8_edit *)s->ipe_ptr;
    aint->edit_menu = arg - 1;
    rt_edit_set_edflag(s, ECMD_ARB_SETUP_ROTFACE);
    if (arg == 7)
	rt_edit_set_edflag(s, ECMD_ARB_MAIN_MENU);

    rt_edit_process(s);
}
struct rt_edit_menu_item rot8_menu[] = {
    { "ARB8 FACES", NULL, 0 },
    { "Rotate Face 1234", arb8_rot_face, 1 },
    { "Rotate Face 5678", arb8_rot_face, 2 },
    { "Rotate Face 1584", arb8_rot_face, 3 },
    { "Rotate Face 2376", arb8_rot_face, 4 },
    { "Rotate Face 1265", arb8_rot_face, 5 },
    { "Rotate Face 4378", arb8_rot_face, 6 },
    { "RETURN",         arb8_rot_face, 7 },
    { "", NULL, 0 }
};

static void
arb7_rot_face(struct rt_edit *s, int arg, int UNUSED(a), int UNUSED(b), void *UNUSED(data))
{
    struct rt_arb8_edit *aint = (struct rt_arb8_edit *)s->ipe_ptr;
    aint->edit_menu = arg - 1;
    rt_edit_set_edflag(s, ECMD_ARB_SETUP_ROTFACE);
    if (arg == 7)
	rt_edit_set_edflag(s, ECMD_ARB_MAIN_MENU);

    rt_edit_process(s);
}
struct rt_edit_menu_item rot7_menu[] = {
    { "ARB7 FACES", NULL, 0 },
    { "Rotate Face 1234", arb7_rot_face, 1 },
    { "Rotate Face 567", arb7_rot_face, 2 },
    { "Rotate Face 145", arb7_rot_face, 3 },
    { "Rotate Face 2376", arb7_rot_face, 4 },
    { "Rotate Face 1265", arb7_rot_face, 5 },
    { "Rotate Face 4375", arb7_rot_face, 6 },
    { "RETURN",         arb7_rot_face, 7 },
    { "", NULL, 0 }
};

static void
arb6_rot_face(struct rt_edit *s, int arg, int UNUSED(a), int UNUSED(b), void *UNUSED(data))
{
    struct rt_arb8_edit *aint = (struct rt_arb8_edit *)s->ipe_ptr;
    aint->edit_menu = arg - 1;
    rt_edit_set_edflag(s, ECMD_ARB_SETUP_ROTFACE);
    if (arg == 6)
	rt_edit_set_edflag(s, ECMD_ARB_MAIN_MENU);

    rt_edit_process(s);
}
struct rt_edit_menu_item rot6_menu[] = {
    { "ARB6 FACES", NULL, 0 },
    { "Rotate Face 1234", arb6_rot_face, 1 },
    { "Rotate Face 2365", arb6_rot_face, 2 },
    { "Rotate Face 1564", arb6_rot_face, 3 },
    { "Rotate Face 125", arb6_rot_face, 4 },
    { "Rotate Face 346", arb6_rot_face, 5 },
    { "RETURN",         arb6_rot_face, 6 },
    { "", NULL, 0 }
};

static void
arb5_rot_face(struct rt_edit *s, int arg, int UNUSED(a), int UNUSED(b), void *UNUSED(data))
{
    struct rt_arb8_edit *aint = (struct rt_arb8_edit *)s->ipe_ptr;
    aint->edit_menu = arg - 1;
    rt_edit_set_edflag(s, ECMD_ARB_SETUP_ROTFACE);
    if (arg == 6)
	rt_edit_set_edflag(s, ECMD_ARB_MAIN_MENU);

    rt_edit_process(s);
}

struct rt_edit_menu_item rot5_menu[] = {
    { "ARB5 FACES", NULL, 0 },
    { "Rotate Face 1234", arb5_rot_face, 1 },
    { "Rotate Face 125", arb5_rot_face, 2 },
    { "Rotate Face 235", arb5_rot_face, 3 },
    { "Rotate Face 345", arb5_rot_face, 4 },
    { "Rotate Face 145", arb5_rot_face, 5 },
    { "RETURN",         arb5_rot_face, 6 },
    { "", NULL, 0 }
};

static void
arb4_rot_face(struct rt_edit *s, int arg, int UNUSED(a), int UNUSED(b), void *UNUSED(data))
{
    struct rt_arb8_edit *aint = (struct rt_arb8_edit *)s->ipe_ptr;
    aint->edit_menu = arg - 1;
    rt_edit_set_edflag(s, ECMD_ARB_SETUP_ROTFACE);
    if (arg == 5)
	rt_edit_set_edflag(s, ECMD_ARB_MAIN_MENU);

    rt_edit_process(s);
}
struct rt_edit_menu_item rot4_menu[] = {
    { "ARB4 FACES", NULL, 0 },
    { "Rotate Face 123", arb4_rot_face, 1 },
    { "Rotate Face 124", arb4_rot_face, 2 },
    { "Rotate Face 234", arb4_rot_face, 3 },
    { "Rotate Face 134", arb4_rot_face, 4 },
    { "RETURN",         arb4_rot_face, 5 },
    { "", NULL, 0 }
};

static void
arb_control(struct rt_edit *s, int arg, int UNUSED(a), int UNUSED(b), void *UNUSED(data))
{
    struct rt_arb8_edit *aint = (struct rt_arb8_edit *)s->ipe_ptr;
    aint->edit_menu = arg;
    rt_edit_set_edflag(s, ECMD_ARB_SPECIFIC_MENU);
    rt_edit_process(s);
}
struct rt_edit_menu_item cntrl_menu[] = {
    { "ARB MENU", NULL, 0 },
    { "Move Edges", arb_control, ECMD_ARB_MOVE_EDGE },
    { "Move Faces", arb_control, ECMD_ARB_MOVE_FACE },
    { "Rotate Faces", arb_control, ECMD_ARB_ROTATE_FACE },
    { "", NULL, 0 }
};

struct rt_edit_menu_item *which_menu[] = {
    point4_menu,
    edge5_menu,
    edge6_menu,
    edge7_menu,
    edge8_menu,
    mv4_menu,
    mv5_menu,
    mv6_menu,
    mv7_menu,
    mv8_menu,
    rot4_menu,
    rot5_menu,
    rot6_menu,
    rot7_menu,
    rot8_menu
};

C_DECL struct rt_edit_menu_item *
rt_edit_arb_menu_item(const struct bn_tol *UNUSED(tol))
{
    return cntrl_menu;
}

C_DECL int
rt_edit_arb_menu_str(struct bu_vls *mstr, const struct rt_db_internal *ip, const struct bn_tol *tol)
{
    if (!mstr || !ip)
	return BRLCAD_ERROR;

    struct rt_edit_menu_item *mip = NULL;
    struct bu_vls vls2 = BU_VLS_INIT_ZERO;
    int arb_type = rt_arb_std_type(ip, tol);

    /* title */
    bu_vls_printf(mstr, "{{ARB MENU} {}}");

    /* build "move edge" menu */
    mip = which_menu[arb_type-4];
    /* submenu title */
    bu_vls_printf(&vls2, "{{%s} {}}", mip->menu_string);
    for (++mip; mip->menu_func != NULL; ++mip)
	bu_vls_printf(&vls2, " {{%s} {}}", mip->menu_string);

    bu_vls_printf(mstr, " {{%s} {%s}}", cntrl_menu[1].menu_string, bu_vls_addr(&vls2));
    bu_vls_trunc(&vls2, 0);

    /* build "move face" menu */
    mip = which_menu[arb_type+1];
    /* submenu title */
    bu_vls_printf(&vls2, "{{%s} {}}", mip->menu_string);
    for (++mip; mip->menu_func != NULL; ++mip)
	bu_vls_printf(&vls2, " {{%s} {}}", mip->menu_string);

    bu_vls_printf(mstr, " {{%s} {%s}}", cntrl_menu[2].menu_string, bu_vls_addr(&vls2));
    bu_vls_trunc(&vls2, 0);

    /* build "rotate face" menu */
    mip = which_menu[arb_type+6];
    /* submenu title */
    bu_vls_printf(&vls2, "{{%s} {}}", mip->menu_string);
    for (++mip; mip->menu_func != NULL; ++mip)
	bu_vls_printf(&vls2, " {{%s} {}}", mip->menu_string);

    bu_vls_printf(mstr, " {{%s} {%s}}", cntrl_menu[3].menu_string, bu_vls_addr(&vls2));
    bu_vls_free(&vls2);

    return BRLCAD_OK;
}

C_DECL const char *
rt_edit_arb_keypoint(
	point_t *pt,
	const char *keystr,
	const mat_t mat,
	struct rt_edit *s,
	const struct bn_tol *tol)
{
    struct rt_db_internal *ip = &s->es_int;
    if (!keystr || keystr[0] != 'V') {
	static const char *v1 = "V1";
	keystr = v1;
    }
    return OBJ[ip->idb_type].ft_keypoint(pt, keystr, mat, ip, tol);
}

C_DECL void
rt_edit_arb_e_axes_pos(
	struct rt_edit *s,
	const struct rt_db_internal *ip,
       	const struct bn_tol *tol
       	)
{
    struct rt_arb8_edit *a = (struct rt_arb8_edit *)s->ipe_ptr;
    int i = 0;
    const short earb8[12][18] = earb8_edit_array;
    const short earb7[12][18] = earb7_edit_array;
    const short earb6[10][18] = earb6_edit_array;
    const short earb5[9][18] = earb5_edit_array;
    const int local_arb_faces[5][24] = rt_arb_faces;

    struct rt_arb_internal *arb = (struct rt_arb_internal *)ip->idb_ptr;
    RT_ARB_CK_MAGIC(arb);

    int arb_type = rt_arb_std_type(ip, tol);

    switch (s->edit_flag) {
	case EARB:
	    switch (arb_type) {
		case ARB5:
		    i = earb5[a->edit_menu][0];
		    break;
		case ARB6:
		    i = earb6[a->edit_menu][0];
		    break;
		case ARB7:
		    i = earb7[a->edit_menu][0];
		    break;
		case ARB8:
		    i = earb8[a->edit_menu][0];
		    break;
		default:
		    i = 0;
		    break;
	    }
	    break;
	case PTARB:
	    switch (arb_type) {
		case ARB4:
		    i = a->edit_menu;	/* index for point 1, 2, 3 or 4 */
		    break;
		case ARB5:
		case ARB7:
		    i = 4;	/* index for point 5 */
		    break;
		case ARB6:
		    /* edit_menu holds the menu-arg (8=pt5, 9=pt6); map to location */
		    i = (a->edit_menu == 9) ? 6 : 4;	/* index for point 5 or 6 */
		    break;
		default:
		    i = 0;
		    break;
	    }
	    break;
	case ECMD_ARB_MOVE_FACE:
	    switch (arb_type) {
		case ARB4:
		    i = local_arb_faces[0][a->edit_menu * 4];
		    break;
		case ARB5:
		    i = local_arb_faces[1][a->edit_menu * 4];
		    break;
		case ARB6:
		    i = local_arb_faces[2][a->edit_menu * 4];
		    break;
		case ARB7:
		    i = local_arb_faces[3][a->edit_menu * 4];
		    break;
		case ARB8:
		    i = local_arb_faces[4][a->edit_menu * 4];
		    break;
		default:
		    i = 0;
		    break;
	    }
	    break;
	case ECMD_ARB_ROTATE_FACE:
	    i = a->fixv;
	    break;
	default:
	    i = 0;
	    break;
    }
    MAT4X3PNT(s->curr_e_axes_pos, s->e_mat, arb->pt[i]);
}

/*
 * given the index of a vertex of the arb currently being edited,
 * return 1 if this vertex should appear in the editor
 * return 0 if this vertex is a duplicate of one of the above
 */
static int
useThisVertex(int idx, int *uvec, int *svec)
{
    int i;

    for (i=0; i<8 && uvec[i] != -1; i++)
	if (uvec[i] == idx)
	    return 1;

    if (svec[0] != 0 && idx == svec[2])
       	return 1;

    if (svec[1] != 0 && idx == svec[2+svec[0]])
       	return 1;

    return 0;
}

#define V3BASE2LOCAL(_pt) (_pt)[X]*base2local, (_pt)[Y]*base2local, (_pt)[Z]*base2local

C_DECL void
rt_edit_arb_write_params(
	struct bu_vls *p,
       	const struct rt_db_internal *ip,
       	const struct bn_tol *tol,
	fastf_t base2local)
{
    /* uvec, svec and cgtype are purely local scratch; write_params is only
     * ever called during a tedit session that immediately reads the file back
     * via read_params, so there is no need for these to persist across calls. */
    int uvec[8];
    int svec[11];
    int cgtype = 8;
    struct rt_arb_internal *arb = (struct rt_arb_internal *)ip->idb_ptr;
    RT_ARB_CK_MAGIC(arb);

    for (int i=0; i<8; i++) uvec[i] = -1;
    rt_arb_get_cgtype(&cgtype, arb, tol, uvec, svec);
    int j = 0;
    for (int i=0; i<8; i++) {
	if (useThisVertex(i, uvec, svec)) {
	    j++;
	    bu_vls_printf(p, "pt[%d]: %.9f %.9f %.9f\n", j, V3BASE2LOCAL(arb->pt[i]));
	}
    }
}

C_DECL int
rt_edit_arb_read_params(
	struct rt_db_internal *ip,
	const char *fc,
	const struct bn_tol *tol,
	fastf_t local2base
	)
{
    struct rt_arb_internal *arb = (struct rt_arb_internal *)ip->idb_ptr;
    RT_ARB_CK_MAGIC(arb);

    if (!fc || !isfinite(local2base) || local2base <= 0.0)
	return BRLCAD_ERROR;

    int uvec[8];
    int svec[11];
    int cgtype = ARB8;
    for (int i = 0; i < ARB8_VERTEX_COUNT; ++i)
	uvec[i] = -1;
    if (!rt_arb_get_cgtype(&cgtype, arb, tol, uvec, svec))
	return BRLCAD_ERROR;

    struct rt_arb_internal staged = *arb;
    char *buffer = bu_strdup(fc);
    char *cursor = buffer;
    int expected_index = 1;
    for (int i = 0; i < ARB8_VERTEX_COUNT; ++i) {
	if (useThisVertex(i, uvec, svec)) {
	    char *line = edit_param_next_line(&cursor);
	    if (!line)
		goto failure;
	    const char *coords = line;
	    int index = 0, prefix_length = 0;
	    if (!bu_strncmp(line, "pt[", 3)) {
		if (sscanf(line, "pt[%d]: %n", &index,
			&prefix_length) != 1 || !prefix_length ||
		    index != expected_index)
		    goto failure;
		coords += prefix_length;
	    }
	    double x, y, z;
	    int end = 0;
	    if (sscanf(coords, " %lf %lf %lf %n", &x, &y, &z, &end) != 3 ||
		!end || coords[end] || !isfinite(x) || !isfinite(y) ||
		!isfinite(z))
		goto failure;
	    VSET(staged.pt[i], x * local2base, y * local2base,
		z * local2base);
	    if (!isfinite(staged.pt[i][X]) || !isfinite(staged.pt[i][Y]) ||
		!isfinite(staged.pt[i][Z]))
		goto failure;
	    ++expected_index;
	}
    }

    if (edit_param_next_line(&cursor))
	goto failure;

    /* Duplicate vertices retain the original ARB variant. */
    if (svec[0] > 0) {
	for (int i=1; i<svec[0]; i++) {
	    int start = 2;
	    VMOVE(staged.pt[svec[start+i]], staged.pt[svec[start]]);
	}
    }
    if (svec[1] > 0) {
	int start = 2 + svec[0];
	for (int i=1; i<svec[1]; i++) {
	    VMOVE(staged.pt[svec[start+i]], staged.pt[svec[start]]);
	}
    }

    if (rt_arb_check_points(&staged, cgtype, tol))
	goto failure;
    memcpy(arb->pt, staged.pt, sizeof(staged.pt));
    bu_free(buffer, "ARB parameter text");
    return BRLCAD_OK;

failure:
    bu_free(buffer, "ARB parameter text");
    return BRLCAD_ERROR;
}

#define RT_ARB_EDIT_EDGE 0
#define RT_ARB_EDIT_POINT 1
#define RT_ARB7_MOVE_POINT_5 11
#define RT_ARB6_MOVE_POINT_5 8
#define RT_ARB6_MOVE_POINT_6 9
#define RT_ARB5_MOVE_POINT_5 8
#define RT_ARB4_MOVE_POINT_4 3

int
rt_arb_move_edge(struct bu_vls *error_msg_ret,
		 struct rt_arb_internal *arb,
		 vect_t thru,
		 int bp1,
		 int bp2,
		 int end1,
		 int end2,
		 const vect_t dir,
		 plane_t planes[6],
		 const struct bn_tol *tol)
{
    fastf_t t1, t2;

    if (bg_isect_line3_plane(&t1, thru, dir, planes[bp1], tol) < 0 ||
	bg_isect_line3_plane(&t2, thru, dir, planes[bp2], tol) < 0) {
	bu_vls_printf(error_msg_ret, "edge (direction) parallel to face normal\n");
	return 1;
    }

    RT_ARB_CK_MAGIC(arb);

    VJOIN1(arb->pt[end1], thru, t1, dir);
    VJOIN1(arb->pt[end2], thru, t2, dir);

    return 0;
}

int
rt_arb_edit_type(struct bu_vls *error_msg_ret,
		 struct rt_edit *s,
		 struct rt_arb_internal *arb,
		 int arb_type,
		 const struct bn_tol *tol)
{
    int nat_type = arb_type;

    if (nat_type <= 0) {
	if (s) {
	    nat_type = rt_arb_std_type(&s->es_int, s->tol ? s->tol : tol);
	} else {
	    int uvec[8], svec[11];
	    if (rt_arb_get_cgtype(&nat_type, arb, tol, uvec, svec) == 0)
		nat_type = 0;
	}
    }

    if (s) {
	const char *type_opt = rt_edit_get_opt(s, "type");
	if (type_opt) {
	    int req_type = 0;
	    if (BU_STR_EQUIV(type_opt, "arb4") || BU_STR_EQUAL(type_opt, "4")) req_type = ARB4;
	    else if (BU_STR_EQUIV(type_opt, "arb5") || BU_STR_EQUAL(type_opt, "5")) req_type = ARB5;
	    else if (BU_STR_EQUIV(type_opt, "arb6") || BU_STR_EQUAL(type_opt, "6")) req_type = ARB6;
	    else if (BU_STR_EQUIV(type_opt, "arb7") || BU_STR_EQUAL(type_opt, "7")) req_type = ARB7;
	    else if (BU_STR_EQUIV(type_opt, "arb8") || BU_STR_EQUAL(type_opt, "8")) req_type = ARB8;

	    if (req_type > 0) {
		if (req_type < nat_type) {
		    if (error_msg_ret)
			bu_vls_printf(error_msg_ret, "rt_arb_edit: arb type %s requested, but geometry requires at least arb%d\n", type_opt, nat_type);
		    return 0;
		}
		return req_type;
	    }

	    if (error_msg_ret)
		bu_vls_printf(error_msg_ret, "rt_arb_edit: unknown arb type option '%s'\n", type_opt);
	    return 0;
	}
    }

    return nat_type;
}

int
rt_arb_edit(struct bu_vls *error_msg_ret,
	    struct rt_arb_internal *arb,
	    struct rt_edit *s,
	    int arb_type,
	    int edit_type,
	    int flags,
	    vect_t pos_model,
	    plane_t planes[6],
	    const struct bn_tol *tol)
{
    static const int arb_edit_counts[ARB8 - ARB4 + 1] = {5, 9, 10, 12, 12};
    int pt1 = 0, pt2 = 0, bp1, bp2, newp, p1, p2, p3;
    const short *edptr;		/* pointer to arb edit array */
    const short *final;		/* location of points to redo */
    int i;
    const int *iptr;
    int edit_class = RT_ARB_EDIT_EDGE;
    const short earb8[12][18] = earb8_edit_array;
    const short earb7[12][18] = earb7_edit_array;
    const short earb6[10][18] = earb6_edit_array;
    const short earb5[9][18] = earb5_edit_array;
    const short earb4[5][18] = earb4_edit_array;

    RT_ARB_CK_MAGIC(arb);

    arb_type = rt_arb_edit_type(error_msg_ret, s, arb, arb_type, tol);
    if (arb_type < ARB4 || arb_type > ARB8)
	return 1;

    if (edit_type < 0 || edit_type >= arb_edit_counts[arb_type - ARB4]) {
	if (error_msg_ret)
	    bu_vls_printf(error_msg_ret, "rt_arb_edit: bad edit index %d for ARB%d\n", edit_type, arb_type);
	return 1;
    }

    /* Intersections and plane updates can fail after changing several points. */
    struct rt_arb_internal *original_arb = arb;
    plane_t *original_planes = planes;
    struct rt_arb_internal candidate = *arb;
    plane_t candidate_planes[6];
    vect_t edit_position;
    memcpy(candidate_planes, planes, sizeof(candidate_planes));
    VMOVE(edit_position, pos_model);
    arb = &candidate;
    planes = candidate_planes;

    /* set the pointer */
    switch (arb_type) {
	case ARB4:
	    edptr = &earb4[edit_type][0];
	    final = &earb4[edit_type][16];

	    if (edit_type == RT_ARB4_MOVE_POINT_4)
		edit_type = 4;

	    edit_class = RT_ARB_EDIT_POINT;

	    break;
	case ARB5:
	    edptr = &earb5[edit_type][0];
	    final = &earb5[edit_type][16];

	    if (edit_type == RT_ARB5_MOVE_POINT_5) {
		edit_class = RT_ARB_EDIT_POINT;
		edit_type = 4;
	    }

	    if (edit_class == RT_ARB_EDIT_POINT) {
		edptr = &earb5[8][0];
		final = &earb5[8][16];
	    }

	    break;
	case ARB6:
	    edptr = &earb6[edit_type][0];
	    final = &earb6[edit_type][16];

	    if (edit_type == RT_ARB6_MOVE_POINT_5) {
		edit_class = RT_ARB_EDIT_POINT;
		edit_type = 4;
	    } else if (edit_type == RT_ARB6_MOVE_POINT_6) {
		edit_class = RT_ARB_EDIT_POINT;
		edit_type = 6;
	    }

	    if (edit_class == RT_ARB_EDIT_POINT) {
		i = 9;
		if (edit_type == 4)
		    i = 8;
		edptr = &earb6[i][0];
		final = &earb6[i][16];
	    }

	    break;
	case ARB7:
	    edptr = &earb7[edit_type][0];
	    final = &earb7[edit_type][16];

	    if (edit_type == RT_ARB7_MOVE_POINT_5) {
		edit_class = RT_ARB_EDIT_POINT;
		edit_type = 4;
	    }

	    if (edit_class == RT_ARB_EDIT_POINT) {
		edptr = &earb7[11][0];
		final = &earb7[11][16];
	    }

	    break;
	case ARB8:
	    edptr = &earb8[edit_type][0];
	    final = &earb8[edit_type][16];

	    break;
	default:
	    bu_vls_printf(error_msg_ret, "rt_arb_edit: unknown ARB type\n");

	    return 1;
    }

    /* do the arb editing */
    if (edit_class == RT_ARB_EDIT_POINT) {
	/* moving a point - not an edge */
	VMOVE(arb->pt[edit_type], edit_position);
	edptr += 4;
    } else if (edit_class == RT_ARB_EDIT_EDGE) {
	vect_t edge_dir;

	/* moving an edge */
	pt1 = *edptr++;
	pt2 = *edptr++;

	if (flags & RT_ARB_EDIT_EDGE_DIR) {
	    VMOVE(edge_dir, edit_position);
	    VMOVE(edit_position, arb->pt[pt1]);
	} else {
	    /* calculate edge direction */
	    VSUB2(edge_dir, arb->pt[pt2], arb->pt[pt1]);
	}

	if (ZERO(MAGNITUDE(edge_dir)))
	    goto err;

	/* bounding planes bp1, bp2 */
	bp1 = *edptr++;
	bp2 = *edptr++;

	/* move the edge */
	if (rt_arb_move_edge(error_msg_ret, arb, edit_position, bp1, bp2, pt1, pt2,
			     edge_dir, planes, tol))
	    goto err;
    }

    /* editing is done - insure planar faces */
    /* redo plane eqns that changed */
    newp = *edptr++; 	/* plane to redo */

    if (newp == 9)	/* special flag --> redo all the planes */
	if (rt_arb_calc_planes(error_msg_ret, arb, arb_type, planes, tol))
	    goto err;

    if (newp >= 0 && newp < 6) {
	for (i = 0; i < 3; i++) {
	    /* redo this plane (newp), use points p1, p2, p3 */
	    p1 = *edptr++;
	    p2 = *edptr++;
	    p3 = *edptr++;

	    if (bg_make_plane_3pnts(planes[newp], arb->pt[p1], arb->pt[p2],
				 arb->pt[p3], tol))
		goto err;

	    /* next plane */
	    if ((newp = *edptr++) == -1 || newp == 8)
		break;
	}
    }

    if (newp == 8) {
	/* special...redo next planes using pts defined in faces */
	const int arb_faces[5][24] = rt_arb_faces;
	for (i = 0; i < 3; i++) {
	    if ((newp = *edptr++) == -1)
		break;

	    iptr = &arb_faces[arb_type-4][4*newp];
	    p1 = *iptr++;
	    p2 = *iptr++;
	    p3 = *iptr++;

	    if (bg_make_plane_3pnts(planes[newp], arb->pt[p1], arb->pt[p2],
				 arb->pt[p3], tol))
		goto err;
	}
    }

    /* the changed planes are all redone
     * push necessary points back into the planes
     */
    edptr = final;	/* point to the correct location */
    for (i = 0; i < 2; i++) {
	const plane_t *c_planes = (const plane_t *)planes;

	if ((p1 = *edptr++) == -1)
	    break;

	/* intersect proper planes to define vertex p1 */

	if (rt_arb_3face_intersect(arb->pt[p1], c_planes, arb_type, p1*3))
	    goto err;
    }

    /* Special case for ARB7: move point 5 .... must
     * recalculate plane 2 = 456
     */
    if (arb_type == ARB7 && edit_class == RT_ARB_EDIT_POINT) {
	if (bg_make_plane_3pnts(planes[2], arb->pt[4], arb->pt[5], arb->pt[6], tol))
	    goto err;
    }

    /* carry along any like points */
    switch (arb_type) {
	case ARB8:
	    break;
	case ARB7:
	    VMOVE(arb->pt[7], arb->pt[4]);
	    break;
	case ARB6:
	    VMOVE(arb->pt[5], arb->pt[4]);
	    VMOVE(arb->pt[7], arb->pt[6]);
	    break;
	case ARB5:
	    for (i=5; i<8; i++)
		VMOVE(arb->pt[i], arb->pt[4]);
	    break;
	case ARB4:
	    VMOVE(arb->pt[3], arb->pt[0]);
	    for (i=5; i<8; i++)
		VMOVE(arb->pt[i], arb->pt[4]);
	    break;
    }

    if (s) {
	struct rt_arb_internal repaired_arb;
	if (rt_arb_repair(&repaired_arb, arb, tol, RT_ARB_REPAIR_SNAP_VERTICES) < 0) {
	    bu_vls_printf(error_msg_ret, "rt_arb_edit: edit produced an invalid ARB that could not be repaired\n");
	    (void)rt_arb_validate(error_msg_ret, arb, tol, NULL);
	    goto err;
	}
	memcpy(arb->pt, repaired_arb.pt, sizeof(point_t) * 8);
    } else {
	if (rt_arb_check_points(arb, arb_type, tol) < 0)
	    goto err;
    }

    memcpy(original_arb->pt, candidate.pt, sizeof(candidate.pt));
    memcpy(original_planes, candidate_planes, sizeof(candidate_planes));
    return 0;		/* OK */

err:
    /* Error handling */
    bu_vls_printf(error_msg_ret, "cannot move edge: %d%d\n", pt1+1, pt2+1);
    return 1;		/* BAD */
}

/*
 * An ARB edge is moved by finding the direction of the line
 * containing the edge and the 2 "bounding" planes.  The new edge is
 * found by intersecting the new line location with the bounding
 * planes.  The two "new" planes thus defined are calculated and the
 * affected points are calculated by intersecting planes.  This keeps
 * ALL faces planar.
 *
 */
int
editarb(struct rt_edit *s, vect_t pos_model)
{
    int ret = 0;
    struct rt_arb8_edit *a = (struct rt_arb8_edit *)s->ipe_ptr;
    struct rt_arb_internal *arb = (struct rt_arb_internal *)s->es_int.idb_ptr;
    int arb_type = rt_arb_edit_type(s->log_str, s, arb, 0, s->tol);
    if (arb_type == 0)
	return BRLCAD_ERROR;

    struct bu_vls error_msg = BU_VLS_INIT_ZERO;
    if (rt_arb_calc_planes(&error_msg, arb, arb_type, a->es_peqn, s->tol)) {
	bu_vls_printf(s->log_str, "\nCannot calculate plane equations for ARB8\n");
	bu_vls_free(&error_msg);
	return BRLCAD_ERROR;
    }
    bu_vls_free(&error_msg);

    ret = rt_arb_edit(s->log_str, arb, s, arb_type, a->edit_menu, a->newedge ? RT_ARB_EDIT_EDGE_DIR : RT_ARB_EDIT_DEFAULT, pos_model, (plane_t *)a->es_peqn, s->tol);

    // rt_arb_edit doesn't zero out our global, so
    // reset once operation is complete.
    a->newedge = 0;

    if (ret) {
	rt_edit_set_edflag(s, RT_EDIT_IDLE);
    }

    return ret;
}

void
ecmd_arb_main_menu(struct rt_edit *s)
{
    /* put up control (main) menu for GENARB8s */
    rt_edit_set_edflag(s, RT_EDIT_IDLE);
    bu_clbk_t f = NULL;
    void *d = NULL;
    rt_edit_map_clbk_get(&f, &d, s->m, ECMD_MENU_SET, BU_CLBK_DURING);
    if (!f)
	return;
    (*f)(0, NULL, d, cntrl_menu);
}

int
ecmd_arb_specific_menu(struct rt_edit *s)
{
    struct rt_arb8_edit *aint = (struct rt_arb8_edit *)s->ipe_ptr;

    /* put up specific arb edit menus */
    bu_clbk_t f = NULL;
    void *d = NULL;
    struct rt_arb_internal *arb = (struct rt_arb_internal *)s->es_int.idb_ptr;
    int arb_type = rt_arb_edit_type(s->log_str, s, arb, 0, s->tol);
    if (arb_type == 0)
	return BRLCAD_ERROR;

    rt_edit_set_edflag(s, RT_EDIT_IDLE);
    switch (aint->edit_menu) {
	case ECMD_ARB_MOVE_EDGE:
	    rt_edit_map_clbk_get(&f, &d, s->m, ECMD_MENU_SET, BU_CLBK_DURING);
	    if (!f)
		return BRLCAD_ERROR;
	    (*f)(0, NULL, d, which_menu[arb_type-4]);
	    return BRLCAD_OK;
	case ECMD_ARB_MOVE_FACE:
	    rt_edit_map_clbk_get(&f, &d, s->m, ECMD_MENU_SET, BU_CLBK_DURING);
	    if (!f)
		return BRLCAD_ERROR;
	    (*f)(0, NULL, d, which_menu[arb_type+1]);
	    return BRLCAD_OK;
	case ECMD_ARB_ROTATE_FACE:
	    rt_edit_map_clbk_get(&f, &d, s->m, ECMD_MENU_SET, BU_CLBK_DURING);
	    if (!f)
		return BRLCAD_ERROR;
	    (*f)(0, NULL, d, which_menu[arb_type+6]);
	    return BRLCAD_OK;
	default:
	    bu_vls_printf(s->log_str, "Bad menu item.\n");
	    rt_edit_map_clbk_get(&f, &d, s->m, ECMD_PRINT_RESULTS, BU_CLBK_DURING);
	    if (f)
		(*f)(0, NULL, d, NULL);
	    return BRLCAD_ERROR;
    }
}

static int
edarb_canonicalize(struct rt_edit *s, struct rt_arb_internal *arb)
{
    struct rt_arb_internal repaired_arb;
    int repair_ret;

    /* Attempt to repair the edited points into a valid ARB4-ARB8 */
    repair_ret = rt_arb_repair(&repaired_arb, arb, s->tol, RT_ARB_REPAIR_SNAP_VERTICES);
    if (repair_ret < 0) {
        if (s && s->log_str) {
            bu_vls_printf(s->log_str, "Error: edit produced an invalid ARB that could not be repaired.\n");
        }
        return BRLCAD_ERROR;
    }

    /* Update points with the repaired/canonicalized ones */
    memcpy(arb->pt, repaired_arb.pt, sizeof(point_t) * 8);

    return BRLCAD_OK;
}

static int
arb_move_face_to_point(struct rt_edit *s, const point_t target)
{
    struct rt_arb8_edit *a = (struct rt_arb8_edit *)s->ipe_ptr;
    struct rt_arb_internal *arb = (struct rt_arb_internal *)s->es_int.idb_ptr;
    struct rt_arb_internal candidate;
    plane_t planes[6];
    struct bu_vls error_msg = BU_VLS_INIT_ZERO;
    int arb_type;

    RT_ARB_CK_MAGIC(arb);
    if (a->edit_menu < 0 || a->edit_menu >= ARB8_FACE_COUNT) {
	bu_vls_printf(s->log_str, "Invalid ARB face index %d\n", a->edit_menu);
	return BRLCAD_ERROR;
    }

    candidate = *arb;
    memcpy(planes, a->es_peqn, sizeof(planes));
    planes[a->edit_menu][W] = VDOT(planes[a->edit_menu], target);
    arb_type = rt_arb_edit_type(s->log_str, s, arb, 0, s->tol);
    if (!arb_type)
	return BRLCAD_ERROR;

    if (rt_arb_calc_points(&candidate, arb_type, (const plane_t *)planes, s->tol)) {
	bu_vls_printf(s->log_str, "Cannot calculate ARB points\n");
	return BRLCAD_ERROR;
    }
    if (edarb_canonicalize(s, &candidate) != BRLCAD_OK)
	return BRLCAD_ERROR;

    if (rt_arb_calc_planes(&error_msg, &candidate, arb_type, planes, s->tol)) {
	bu_vls_printf(s->log_str, "%s", bu_vls_cstr(&error_msg));
	bu_vls_free(&error_msg);
	return BRLCAD_ERROR;
    }
    bu_vls_free(&error_msg);

    memcpy(arb->pt, candidate.pt, sizeof(arb->pt));
    memcpy(a->es_peqn, planes, sizeof(planes));
    return BRLCAD_OK;
}

static int
arb_numeric_target(point_t target, struct rt_edit *s, int *edit_menu)
{
    const fastf_t *coords = s->e_para;
    point_t model_point;

    if (s->e_inpara == 4) {
	if (!(coords[0] >= 0.0 && coords[0] < ARB8_EDGE_COUNT) ||
	    !EQUAL(coords[0], (fastf_t)(int)coords[0])) {
	    bu_vls_printf(s->log_str, "ARB edit index must be an integer\n");
	    return BRLCAD_ERROR;
	}
	*edit_menu = (int)coords[0];
	coords++;
    } else if (s->e_inpara != 3) {
	bu_vls_printf(s->log_str, "ERROR: three arguments needed\n");
	s->e_inpara = 0;
	return BRLCAD_ERROR;
    }

    VSCALE(model_point, coords, s->local2base);
    if (s->mv_context)
	MAT4X3PNT(target, s->e_invmat, model_point);
    else
	VMOVE(target, model_point);

    return BRLCAD_OK;
}

int
ecmd_arb_move_face(struct rt_edit *s)
{
    struct rt_arb8_edit *a = (struct rt_arb8_edit *)s->ipe_ptr;

    if (!s->e_inpara)
	return BRLCAD_OK;

    point_t target;
    if (arb_numeric_target(target, s, &a->edit_menu) != BRLCAD_OK)
	return BRLCAD_ERROR;
    return arb_move_face_to_point(s, target);
}

void
ecmd_arb_setup_rotface(struct rt_edit *s)
{
    struct rt_arb8_edit *a = (struct rt_arb8_edit *)s->ipe_ptr;
    bu_clbk_t f = NULL;
    void *d = NULL;

    struct rt_arb_internal *arb = (struct rt_arb_internal *)s->es_int.idb_ptr;
    RT_ARB_CK_MAGIC(arb);

    rt_edit_map_clbk_get(&f, &d, s->m, ECMD_ARB_SETUP_ROTFACE, BU_CLBK_DURING);
    if (f) {
	a->fixv = (*f)(0, NULL, d, s);
    } else if (s->e_inpara >= 1) {
	/* Non-interactive path: caller supplies the 1-based vertex index
	 * directly in e_para[0].  This allows programmatic / test use
	 * without registering an interactive callback. */
	fastf_t fixed_vertex = s->e_para[0];
	if (fixed_vertex < 1.0 || fixed_vertex > ARB8_VERTEX_COUNT ||
	    !EQUAL(fixed_vertex, floor(fixed_vertex))) {
	    bu_vls_printf(s->log_str,
		    "ERROR: fixed vertex must be an integer from 1 to %d\n",
		    ARB8_VERTEX_COUNT);
	    s->e_inpara = 0;
	    return;
	}
	a->fixv = (int)fixed_vertex;
	s->e_inpara = 0;
    } else {
	bu_vls_printf(s->log_str,
		"ERROR: ECMD_ARB_SETUP_ROTFACE: no callback and no e_para fixv\n");
	return;
    }

    a->fixv--;
    rt_edit_set_edflag(s, ECMD_ARB_ROTATE_FACE);
    s->edit_mode = RT_PARAMS_EDIT_ROT;

    /* draw arrow, etc. */
    int vs_flag = 1;
    f = NULL; d = NULL;
    rt_edit_map_clbk_get(&f, &d, s->m, ECMD_VIEW_SET_FLAG, BU_CLBK_DURING);
    if (f)
	(*f)(0, NULL, d, &vs_flag);

    /* eaxes */
    int e_flag = 1;
    rt_edit_map_clbk_get(&f, &d, s->m, ECMD_EAXES_POS, BU_CLBK_DURING);
    if (f)
	(*f)(0, NULL, d, &e_flag);
}

int
ecmd_arb_rotate_face(struct rt_edit *s)
{
    struct rt_arb8_edit *a = (struct rt_arb8_edit *)s->ipe_ptr;
    const fastf_t *angles = s->e_para;
    int angle_count = s->e_inpara;

    /* rotate a GENARB8 defining plane through a fixed vertex */
    fastf_t *eqp;
    bu_clbk_t f = NULL;
    void *d = NULL;

    struct rt_arb_internal *arb = (struct rt_arb_internal *)s->es_int.idb_ptr;
    RT_ARB_CK_MAGIC(arb);

    if (angle_count == 5) {
	if (!(angles[0] >= 0.0 && angles[0] < ARB8_FACE_COUNT) ||
	    !(angles[1] >= 0.0 && angles[1] < ARB8_VERTEX_COUNT) ||
	    !EQUAL(angles[0], (fastf_t)(int)angles[0]) ||
	    !EQUAL(angles[1], (fastf_t)(int)angles[1])) {
	    bu_vls_printf(s->log_str, "ARB face and vertex indexes must be integers\n");
	    return BRLCAD_ERROR;
	}
	a->edit_menu = (int)angles[0];
	a->fixv = (short)angles[1];
	angles += 2;
	angle_count = 3;
	{
	    struct bu_vls error_msg = BU_VLS_INIT_ZERO;
	    int arb_type2 = rt_arb_edit_type(s->log_str, s, arb, 0, s->tol);
	    if (arb_type2 == 0)
		return BRLCAD_ERROR;
	    if (rt_arb_calc_planes(&error_msg, arb, arb_type2, a->es_peqn, s->tol)) {
		bu_vls_printf(s->log_str, "Cannot calculate plane equations for ARB8\n");
		bu_vls_free(&error_msg);
		return BRLCAD_ERROR;
	    }
	    bu_vls_free(&error_msg);
	}
    }

    if (a->edit_menu < 0 || a->edit_menu >= ARB8_FACE_COUNT ||
	a->fixv < 0 || a->fixv >= ARB8_VERTEX_COUNT) {
	bu_vls_printf(s->log_str, "Invalid ARB face or fixed vertex index\n");
	return BRLCAD_ERROR;
    }

    if (s->e_inpara) {

	vect_t work;
	mat_t invsolr;
	vect_t tempvec;
	fastf_t rota, fb_a;

	/*
	 * Keyboard parameters in degrees.
	 * First, cancel any existing rotations,
	 * then perform new rotation
	 */
	bn_mat_inv(invsolr, s->acc_rot_sol);
	eqp = &a->es_peqn[a->edit_menu][0];	/* a->edit_menu==plane of interest */
	VMOVE(work, eqp);
	MAT4X3VEC(eqp, invsolr, work);

	if (angle_count == 3) {
	    /* 3 params:  absolute X, Y, Z rotations */
	    /* Build completely new rotation change */
	    MAT_IDN(s->model_changes);
	    bn_mat_angles(s->model_changes,
		    angles[0],
		    angles[1],
		    angles[2]);
	    MAT_COPY(s->acc_rot_sol, s->model_changes);

	    /* Borrow s->incr_change matrix here */
	    bn_mat_mul(s->incr_change, s->model_changes, invsolr);
	    if (s->mv_context) {
		/* calculate rotations about keypoint */
		mat_t edit;
		bn_mat_xform_about_pnt(edit, s->incr_change, s->e_keypoint);

		/* We want our final matrix (mat) to xform the original solid
		 * to the position of this instance of the solid, perform the
		 * current edit operations, then xform back.
		 * mat = s->e_invmat * edit * s->e_mat
		 */
		mat_t mat, mat1;
		bn_mat_mul(mat1, edit, s->e_mat);
		bn_mat_mul(mat, s->e_invmat, mat1);
		MAT_IDN(s->incr_change);
		/* work contains original a->es_peqn[a->edit_menu][0] */
		MAT4X3VEC(eqp, mat, work);
	    } else {
		VMOVE(work, eqp);
		MAT4X3VEC(eqp, s->model_changes, work);
	    }
	} else if (angle_count == 2) {
	    /* 2 parameters:  rot, fb were given */
	    rota= angles[0] * DEG2RAD;
	    fb_a  = angles[1] * DEG2RAD;

	    /* calculate normal vector (length = 1) from rot, struct fb */
	    a->es_peqn[a->edit_menu][0] = cos(fb_a) * cos(rota);
	    a->es_peqn[a->edit_menu][1] = cos(fb_a) * sin(rota);
	    a->es_peqn[a->edit_menu][2] = sin(fb_a);
	} else {
	    bu_vls_printf(s->log_str, "Must be < rot fb | xdeg ydeg zdeg >\n");
	    f = NULL; d = NULL;
	    rt_edit_map_clbk_get(&f, &d, s->m, ECMD_PRINT_RESULTS, BU_CLBK_DURING);
	    if (f)
		(*f)(0, NULL, d, NULL);
	    return BRLCAD_ERROR;
	}

	/* point notation of fixed vertex */
	VMOVE(tempvec, arb->pt[a->fixv]);

	/* set D of planar equation to anchor at fixed vertex */
	/* a->edit_menu == plane of interest */
	a->es_peqn[a->edit_menu][W]=VDOT(eqp, tempvec);

	/* Clear out solid rotation */
	MAT_IDN(s->model_changes);

    } else {
	/* Apply incremental changes */
	static vect_t tempvec;
	vect_t work;

	eqp = &a->es_peqn[a->edit_menu][0];
	VMOVE(work, eqp);
	MAT4X3VEC(eqp, s->incr_change, work);

	/* point notation of fixed vertex */
	VMOVE(tempvec, arb->pt[a->fixv]);

	/* set D of planar equation to anchor at fixed vertex */
	/* a->edit_menu == plane of interest */
	a->es_peqn[a->edit_menu][W]=VDOT(eqp, tempvec);
    }

    int arb_type = rt_arb_edit_type(s->log_str, s, arb, 0, s->tol);
    if (arb_type == 0)
	return BRLCAD_ERROR;

    if (rt_arb_calc_points(arb, arb_type, (const plane_t *)a->es_peqn, s->tol)) {
	bu_vls_printf(s->log_str, "Cannot calculate ARB points\n");
	return BRLCAD_ERROR;
    }

    if (edarb_canonicalize(s, arb) != BRLCAD_OK) {
	return BRLCAD_ERROR;
    }
    if (rt_arb_calc_planes(s->log_str, arb, arb_type, a->es_peqn, s->tol))
	return BRLCAD_ERROR;
    MAT_IDN(s->incr_change);

    s->e_inpara = 0;

    return 0;
}

struct arb_point_edit_index {
    int arb_type;
    int vertex;
    int edit_menu;
};

static const struct arb_point_edit_index arb_point_edits[] = {
    {ARB4, 0, 0}, {ARB4, 1, 1}, {ARB4, 2, 2}, {ARB4, 4, 4},
    {ARB4, 4, RT_ARB4_MOVE_POINT_4},
    {ARB5, 4, RT_ARB5_MOVE_POINT_5},
    {ARB6, 4, RT_ARB6_MOVE_POINT_5},
    {ARB6, 6, RT_ARB6_MOVE_POINT_6},
    {ARB7, 4, RT_ARB7_MOVE_POINT_5}
};

static int
arb_point_edit_menu(int arb_type, int index, int vertex_index)
{
    /* Parameter indices name vertices; the older menus name edit-table rows. */
    for (size_t i = 0;
	i < sizeof(arb_point_edits) / sizeof(arb_point_edits[0]); i++) {
	const struct arb_point_edit_index *point = &arb_point_edits[i];
	if (point->arb_type == arb_type &&
	    (vertex_index ? point->vertex : point->edit_menu) == index)
	    return point->edit_menu;
    }
    return -1;
}

static int
arb_point_edit_vertex(int arb_type, int edit_menu)
{
    for (size_t i = 0;
	i < sizeof(arb_point_edits) / sizeof(arb_point_edits[0]); i++) {
	const struct arb_point_edit_index *point = &arb_point_edits[i];
	if (point->arb_type == arb_type && point->edit_menu == edit_menu)
	    return point->vertex;
    }
    return -1;
}

int
edit_arb_element(struct rt_edit *s)
{
    struct rt_arb8_edit *a = (struct rt_arb8_edit *)s->ipe_ptr;

    if (s->e_inpara) {

	vect_t work;
	int parameter_vertex = (s->edit_flag == PTARB && s->e_inpara == 4);
	if (arb_numeric_target(work, s, &a->edit_menu) != BRLCAD_OK)
	    return BRLCAD_ERROR;
	if (s->edit_flag == PTARB) {
	    struct rt_arb_internal *arb = (struct rt_arb_internal *)s->es_int.idb_ptr;
	    int arb_type = rt_arb_edit_type(s->log_str, s, arb, 0, s->tol);
	    int vertex = a->edit_menu;

	    if (arb_type == 0)
		return BRLCAD_ERROR;
	    a->edit_menu = arb_point_edit_menu(arb_type, a->edit_menu,
		parameter_vertex);
	    if (a->edit_menu < 0) {
		bu_vls_printf(s->log_str, "ARB%d has no point edit for vertex %d\n",
			arb_type, vertex);
		return BRLCAD_ERROR;
	    }
	}
	if (editarb(s, work) != BRLCAD_OK)
	    return BRLCAD_ERROR;
    }

    return 0;
}

static int
edarb_select_element(struct rt_edit *s, int command_id)
{
    struct rt_arb8_edit *edit = (struct rt_arb8_edit *)s->ipe_ptr;
    if (!edit || s->e_inpara != 1) {
	bu_vls_printf(s->log_str, "ERROR: one element index is required\n");
	return BRLCAD_ERROR;
    }
    const fastf_t value = s->e_para[0];
    if (!isfinite(value) || value < 0.0 ||
	value >= RT_ARB_EDIT_MAX_EDGES || !EQUAL(value, floor(value))) {
	bu_vls_printf(s->log_str, "ERROR: invalid ARB element index\n");
	return BRLCAD_ERROR;
    }

    struct rt_arb_edit_topology topology;
    if (rt_arb_edit_topology_get(&topology, &s->es_int, s->tol) !=
	    BRLCAD_OK)
	return BRLCAD_ERROR;
    const int requested = (int)value;
    if (!arb_topology_has_index(&topology, command_id, requested)) {
	bu_vls_printf(s->log_str,
	    "ERROR: ARB element index %d is not selectable\n", requested);
	return BRLCAD_ERROR;
    }
    edit->edit_menu = requested;
    s->e_inpara = 0;
    s->edit_mode = RT_PARAMS_EDIT_PICK;
    return BRLCAD_OK;
}

static int
arb_mouse_move_element(struct rt_edit *s, const vect_t mousevec)
{
    static const int clamp_iterations = 32;
    struct rt_arb8_edit *edit = (struct rt_arb8_edit *)s->ipe_ptr;
    struct rt_arb_internal *arb = (struct rt_arb_internal *)s->es_int.idb_ptr;
    struct rt_arb_internal original_arb = *arb;
    struct rt_arb_internal best_arb = original_arb;
    plane_t original_planes[6];
    plane_t best_planes[6];
    struct bu_vls failure = BU_VLS_INIT_ZERO;
    vect_t start_model = VINIT_ZERO;
    vect_t delta_model = VINIT_ZERO;
    vect_t trial_model = VINIT_ZERO;
    vect_t start_view = VINIT_ZERO;
    vect_t delta_view = VINIT_ZERO;
    vect_t pos_view = VINIT_ZERO;	/* Unrotated view space pos */
    vect_t temp = VINIT_ZERO;
    vect_t pos_model = VINIT_ZERO;	/* Rotated screen space pos */
    fastf_t low = 0.0;
    fastf_t high = 1.0;
    int original_edit_flag = s->edit_flag;
    int original_edit_mode = s->edit_mode;
    int log_length = (int)bu_vls_strlen(s->log_str);

    memcpy(original_planes, edit->es_peqn, sizeof(original_planes));
    memcpy(best_planes, original_planes, sizeof(best_planes));
    MAT4X3PNT(pos_view, s->vp->gv_model2view, s->curr_e_axes_pos);
    VMOVE(start_view, pos_view);
    MAT4X3PNT(temp, s->vp->gv_view2model, start_view);
    MAT4X3PNT(start_model, s->e_invmat, temp);
    pos_view[X] = mousevec[X];
    pos_view[Y] = mousevec[Y];
    VSUB2(delta_view, pos_view, start_view);
    MAT4X3PNT(temp, s->vp->gv_view2model, pos_view);
    MAT4X3PNT(pos_model, s->e_invmat, temp);
    if (editarb(s, pos_model) != BRLCAD_OK) {
	if (original_edit_flag != PTARB)
	    return BRLCAD_ERROR;

	bu_vls_strncpy(&failure, bu_vls_cstr(s->log_str) + log_length,
		bu_vls_strlen(s->log_str) - log_length);
	VSUB2(delta_model, pos_model, start_model);
	/* Clamp to the furthest position along the requested drag segment that
	 * remains continuously valid from the starting geometry.  Staying on the
	 * segment preserves the drag direction, avoids sideways jumps, and does
	 * not cross an invalid configuration. */
	for (int iteration = 0; iteration < clamp_iterations; iteration++) {
	    fastf_t fraction = 0.5 * (low + high);

	    *arb = original_arb;
	    memcpy(edit->es_peqn, original_planes, sizeof(original_planes));
	    s->edit_flag = original_edit_flag;
	    s->edit_mode = original_edit_mode;
	    bu_vls_trunc(s->log_str, log_length);
	    VJOIN1(trial_model, start_model, fraction, delta_model);
	    if (editarb(s, trial_model) == BRLCAD_OK) {
		low = fraction;
		best_arb = *arb;
		memcpy(best_planes, edit->es_peqn, sizeof(best_planes));
	    } else {
		high = fraction;
	    }
	    if ((high - low) * MAGNITUDE(delta_model) <= s->tol->dist)
		break;
	}

	if (ZERO(low)) {
	    *arb = original_arb;
	    memcpy(edit->es_peqn, original_planes, sizeof(original_planes));
	    s->edit_flag = original_edit_flag;
	    s->edit_mode = original_edit_mode;
	    bu_vls_trunc(s->log_str, log_length);
	    bu_vls_vlscat(s->log_str, &failure);
	    bu_vls_free(&failure);
	    return BRLCAD_ERROR;
	}

	*arb = best_arb;
	memcpy(edit->es_peqn, best_planes, sizeof(best_planes));
	s->edit_flag = original_edit_flag;
	s->edit_mode = original_edit_mode;
	bu_vls_trunc(s->log_str, log_length);
	VJOIN1(pos_view, start_view, low, delta_view);
    }
    bu_vls_free(&failure);
    edit_abs_tra(s, pos_view);
    return BRLCAD_OK;
}

static int
edarb_move_face_mousevec(struct rt_edit *s, const vect_t mousevec)
{
    vect_t pos_view = VINIT_ZERO;	/* Unrotated view space pos */
    vect_t temp = VINIT_ZERO;
    vect_t pos_model = VINIT_ZERO;	/* Rotated screen space pos */
    MAT4X3PNT(pos_view, s->vp->gv_model2view, s->curr_e_axes_pos);
    pos_view[X] = mousevec[X];
    pos_view[Y] = mousevec[Y];
    MAT4X3PNT(temp, s->vp->gv_view2model, pos_view);
    MAT4X3PNT(pos_model, s->e_invmat, temp);
    if (arb_move_face_to_point(s, pos_model) != BRLCAD_OK)
	return BRLCAD_ERROR;
    edit_abs_tra(s, pos_view);
    return BRLCAD_OK;
}

C_DECL int
rt_edit_arb_edit(struct rt_edit *s)
{
    struct bu_vls error_msg = BU_VLS_INIT_ZERO;
    struct rt_arb_internal *arb = (struct rt_arb_internal *)s->es_int.idb_ptr;
    struct rt_arb8_edit *a = (struct rt_arb8_edit *)s->ipe_ptr;
    RT_ARB_CK_MAGIC(arb);
    struct rt_arb_internal original_arb = *arb;
    plane_t original_planes[6];
    memcpy(original_planes, a->es_peqn, sizeof(original_planes));
    int ret = 0;

    int arb_type = rt_arb_edit_type(s->log_str, s, arb, 0, s->tol);
    if (arb_type == 0)
	return BRLCAD_ERROR;

    int validation_issues = 0;
    (void)rt_arb_validate(NULL, arb, s->tol, &validation_issues);
    int planes_valid = !(validation_issues & RT_ARB_VALIDATE_NONCOPLANAR) &&
	!rt_arb_calc_planes(&error_msg, arb, arb_type, a->es_peqn, s->tol);
    int planes_required = s->edit_flag == ECMD_ARB_MOVE_FACE ||
	s->edit_flag == ECMD_ARB_SETUP_ROTFACE ||
	s->edit_flag == ECMD_ARB_ROTATE_FACE ||
	s->edit_flag == PTARB || s->edit_flag == EARB;
    if (!planes_valid && planes_required) {
	bu_vls_printf(s->log_str,
		"Cannot edit ARB faces or edges without valid face planes: %s",
		bu_vls_cstr(&error_msg));
	bu_vls_free(&error_msg);
	return BRLCAD_ERROR;
    }
    bu_vls_free(&error_msg);


    switch (s->edit_flag) {
	case RT_PARAMS_EDIT_SCALE:
	    /* scale the solid uniformly about its vertex point */
	    ret = edit_sscale(s);
	    goto arb_planecalc;
	case RT_PARAMS_EDIT_TRANS:
	    /* translate solid */
	    edit_stra(s);
	    break;
	case RT_PARAMS_EDIT_ROT:
	    /* rot solid about vertex */
	    edit_srot(s);
	    break;
	case ECMD_ARB_MAIN_MENU:
	    ecmd_arb_main_menu(s);
	    return BRLCAD_OK;
	case ECMD_ARB_SPECIFIC_MENU:
	    if (ecmd_arb_specific_menu(s) != BRLCAD_OK)
		return -1;
	    return BRLCAD_OK;
	case ECMD_ARB_MOVE_FACE:
	    return ecmd_arb_move_face(s);
	case ECMD_ARB_SETUP_ROTFACE:
	    ecmd_arb_setup_rotface(s);
	    break;
	case ECMD_ARB_ROTATE_FACE:
	{
	    mat_t original_acc_rot, original_model_changes, original_incr_change;
	    int original_menu = a->edit_menu;
	    int original_fixv = a->fixv;
	    MAT_COPY(original_acc_rot, s->acc_rot_sol);
	    MAT_COPY(original_model_changes, s->model_changes);
	    MAT_COPY(original_incr_change, s->incr_change);
	    ret = ecmd_arb_rotate_face(s);
	    if (ret) {
		memcpy(arb->pt, original_arb.pt, sizeof(arb->pt));
		memcpy(a->es_peqn, original_planes, sizeof(original_planes));
		MAT_COPY(s->acc_rot_sol, original_acc_rot);
		MAT_COPY(s->model_changes, original_model_changes);
		MAT_COPY(s->incr_change, original_incr_change);
		a->edit_menu = original_menu;
		a->fixv = original_fixv;
		return ret;
	    }
	    /* The plane is current; bypass arb_planecalc below. */
	    return BRLCAD_OK;
	}
	case ECMD_ARB_SELECT_VERTEX:
	case ECMD_ARB_SELECT_EDGE:
	case ECMD_ARB_SELECT_FACE:
	    return edarb_select_element(s, s->edit_flag);
	case PTARB:     /* move an ARB point */
	case EARB:      /* edit an ARB edge */
	    return edit_arb_element(s);
	default:
	    return edit_generic(s);
    }

arb_planecalc:

    if (ret != BRLCAD_OK)
	goto arb_failed;
    /* Rigid and uniform whole-solid transforms preserve an invalid ARB's
     * shape.  They must remain usable even when face-specific editing cannot
     * construct a complete set of planes. */
    if (!planes_valid)
	return ret;
    if (edarb_canonicalize(s, arb) != BRLCAD_OK) {
	goto arb_failed;
    }

    /* must re-calculate the face plane equations for arbs */
    arb_type = rt_arb_edit_type(s->log_str, s, arb, 0, s->tol);
    if (arb_type == 0)
	goto arb_failed;
    if (rt_arb_calc_planes(&error_msg, arb, arb_type, a->es_peqn, s->tol) < 0) {
	bu_vls_printf(s->log_str, "%s", bu_vls_cstr(&error_msg));
	bu_vls_free(&error_msg);
	goto arb_failed;
    }
    bu_vls_free(&error_msg);

    return ret;

arb_failed:
    memcpy(arb->pt, original_arb.pt, sizeof(arb->pt));
    memcpy(a->es_peqn, original_planes, sizeof(original_planes));
    return BRLCAD_ERROR;
}

C_DECL int
rt_edit_arb_edit_xy(
	struct rt_edit *s,
	const vect_t mousevec
	)
{
    vect_t pos_view = VINIT_ZERO;       /* Unrotated view space pos */

    switch (s->edit_flag) {
	case RT_PARAMS_EDIT_SCALE:
	case ECMD_ARB_SETUP_ROTFACE:
	case ECMD_ARB_ROTATE_FACE:
	    edit_sscale_xy(s, mousevec);
	    return 0;
	case RT_PARAMS_EDIT_TRANS:
	    edit_stra_xy(&pos_view, s, mousevec);
	    break;
	case PTARB:
	case EARB:
	    return arb_mouse_move_element(s, mousevec);
	case ECMD_ARB_MOVE_FACE:
	    return edarb_move_face_mousevec(s, mousevec);
	default:
	    return edit_generic_xy(s, mousevec);
    }

    edit_abs_tra(s, pos_view);

    return 0;
}

int
rt_arb_f_eqn(struct rt_edit *s, int argc, const char **argv)
{
    vect_t tempvec;
    struct rt_arb_internal *arb;
    vect_t normal;

    if (!s || argc != 4 || !argv)
	return BRLCAD_ERROR;

    struct rt_arb8_edit *a = (struct rt_arb8_edit *)s->ipe_ptr;
    if (!a || a->edit_menu < 0 || a->edit_menu >= ARB8_FACE_COUNT ||
	a->fixv < 0 || a->fixv >= ARB8_VERTEX_COUNT || !s->es_int.idb_ptr)
	return BRLCAD_ERROR;

    if (s->es_int.idb_type != ID_ARB8) {
	bu_vls_printf(s->log_str, "Eqn: type must be GENARB8\n");
	return BRLCAD_ERROR;
    }

    if (s->edit_flag != ECMD_ARB_ROTATE_FACE) {
	bu_vls_printf(s->log_str, "Eqn: must be rotating a face\n");
	return BRLCAD_ERROR;
    }

    arb = (struct rt_arb_internal *)s->es_int.idb_ptr;
    RT_ARB_CK_MAGIC(arb);

    for (int i = 0; i < 3; i++) {
	if (bu_arg_number_from_str(NULL, (fastf_t *)(&normal[i]), argv[i + 1]) != 1 ||
	    !isfinite(normal[i])) {
	    bu_vls_printf(s->log_str, "Eqn: invalid plane normal\n");
	    return BRLCAD_ERROR;
	}
    }
    if (ZERO(MAGNITUDE(normal))) {
	bu_vls_printf(s->log_str, "Eqn: plane normal cannot be zero\n");
	return BRLCAD_ERROR;
    }
    VUNITIZE(normal);
    VMOVE(a->es_peqn[a->edit_menu], normal);

    VMOVE(tempvec, arb->pt[a->fixv]);
    a->es_peqn[a->edit_menu][W]=VDOT(a->es_peqn[a->edit_menu], tempvec);

    int arb_type = rt_arb_edit_type(s->log_str, s, arb, 0, s->tol);
    if (arb_type == 0)
	return BRLCAD_ERROR;
    if (rt_arb_calc_points(arb, arb_type, (const plane_t *)a->es_peqn, s->tol))
	return BRLCAD_ERROR;

    return BRLCAD_OK;
}

int
rt_arb_edgedir(struct rt_edit *s, int argc, const char **argv)
{
    vect_t slope;
    fastf_t rot, fb_a;

    if (!s || (argc != 3 && argc != 4) || !argv)
	return BRLCAD_ERROR;

    struct rt_arb8_edit *a = (struct rt_arb8_edit *)s->ipe_ptr;
    if (!a || a->edit_menu < 0 || a->edit_menu >= ARB8_EDGE_COUNT ||
	!s->es_int.idb_ptr)
	return BRLCAD_ERROR;

    if (s->edit_flag != EARB) {
	bu_vls_printf(s->log_str, "Not moving an ARB edge\n");
	return BRLCAD_ERROR;
    }

    if (s->es_int.idb_type != ID_ARB8) {
	bu_vls_printf(s->log_str, "Edgedir: solid type must be an ARB\n");
	return BRLCAD_ERROR;
    }

    /* set up slope -
     * if 2 values input assume rot, fb used
     * else assume delta_x, delta_y, delta_z
     */
    if (argc == 3) {
	if (bu_arg_number_from_str(NULL, (fastf_t *)(&rot), argv[1]) != 1 ||
	    bu_arg_number_from_str(NULL, (fastf_t *)(&fb_a), argv[2]) != 1 ||
	    !isfinite(rot) || !isfinite(fb_a)) {
	    bu_vls_printf(s->log_str, "Edgedir: invalid angle\n");
	    return BRLCAD_ERROR;
	}
	rot *= DEG2RAD;
	fb_a *= DEG2RAD;
	slope[0] = cos(fb_a) * cos(rot);
	slope[1] = cos(fb_a) * sin(rot);
	slope[2] = sin(fb_a);
    } else {
	for (int i = 0; i < 3; i++) {
	    if (bu_arg_number_from_str(NULL, (fastf_t *)(&slope[i]), argv[i + 1]) != 1 ||
		!isfinite(slope[i])) {
		bu_vls_printf(s->log_str, "Edgedir: invalid slope\n");
		return BRLCAD_ERROR;
	    }
	}
    }

    if (ZERO(MAGNITUDE(slope))) {
	bu_vls_printf(s->log_str, "BAD slope\n");
	return BRLCAD_ERROR;
    }

    /* get it done */
    a->newedge = 1;
    editarb(s, slope);
    rt_edit_process(s);

    return BRLCAD_OK;
}

void
ext4to6(int pt1, int pt2, int pt3, struct rt_arb_internal *arb, fastf_t peqn[7][4])
{
    point_t pts[8];
    int i;

    VMOVE(pts[0], arb->pt[pt1]);
    VMOVE(pts[1], arb->pt[pt2]);
    VMOVE(pts[4], arb->pt[pt3]);
    VMOVE(pts[5], arb->pt[pt3]);

    /* extrude "distance" to get remaining points */
    VADD2(pts[2], pts[1], &peqn[6][0]);
    VADD2(pts[3], pts[0], &peqn[6][0]);
    VADD2(pts[6], pts[4], &peqn[6][0]);
    VMOVE(pts[7], pts[6]);

    /* copy to the original record */
    for (i=0; i<8; i++)
	VMOVE(arb->pt[i], pts[i]);
}

int
mv_edge(struct rt_arb_internal *arb,
	const vect_t thru,
	const int bp1, const int bp2,
	const int end1, const int end2,
	const vect_t dir,
	const struct bn_tol *tol,
	fastf_t peqn[7][4])
{
    fastf_t t1, t2;

    if (bg_isect_line3_plane(&t1, thru, dir, peqn[bp1], tol) < 0 ||
	bg_isect_line3_plane(&t2, thru, dir, peqn[bp2], tol) < 0) {
	return 1;
    }

    VJOIN1(arb->pt[end1], thru, t1, dir);
    VJOIN1(arb->pt[end2], thru, t2, dir);

    return 0;
}

int
arb_extrude(struct rt_arb_internal *arb,
	int face, fastf_t dist,
	const struct bn_tol *tol,
	fastf_t peqn[7][4])
{
    int type, prod, i, j;
    int uvec[8], svec[11];
    int pt[4];
    struct bu_vls error_msg = BU_VLS_INIT_ZERO;
    struct rt_arb_internal larb;	/* local copy of arb for new way */
    RT_ARB_CK_MAGIC(arb);

    if (rt_arb_get_cgtype(&type, arb, tol, uvec, svec) == 0) type = 0;
    if (type != 8 && type != 6 && type != 4) {return 1;}

    memcpy((char *)&larb, (char *)arb, sizeof(struct rt_arb_internal));

    if ((type == ARB6 || type == ARB4) && face < 1000) {
	/* 3 point face */
	pt[0] = face / 100;
	i = face - (pt[0]*100);
	pt[1] = i / 10;
	pt[2] = i - (pt[1]*10);
	pt[3] = 1;
    } else {
	pt[0] = face / 1000;
	i = face - (pt[0]*1000);
	pt[1] = i / 100;
	i = i - (pt[1]*100);
	pt[2] = i / 10;
	pt[3] = i - (pt[2]*10);
    }

    /* user can input face in any order - will use product of
     * face points to distinguish faces:
     *    product       face
     *       24         1234 for ARB8
     *     1680         5678 for ARB8
     *      252         2367 for ARB8
     *      160         1548 for ARB8
     *      672         4378 for ARB8
     *       60         1256 for ARB8
     *	     10	         125 for ARB6
     *	     72	         346 for ARB6
     * --- special case to make ARB6 from ARB4
     * ---   provides easy way to build ARB6's
     *        6	         123 for ARB4
     *	      8	         124 for ARB4
     *	     12	         134 for ARB4
     *	     24	         234 for ARB4
     */
    prod = 1;
    for (i = 0; i <= 3; i++) {
	prod *= pt[i];
	if (type == ARB6 && pt[i] == 6)
	    pt[i]++;
	if (type == ARB4 && pt[i] == 4)
	    pt[i]++;
	pt[i]--;
	if (pt[i] > 7) {
	    return 1;
	}
    }

    /* find plane containing this face */
    if (bg_make_plane_3pnts(peqn[6], larb.pt[pt[0]], larb.pt[pt[1]],
			 larb.pt[pt[2]], tol)) {
	return 1;
    }

    /* get normal vector of length == dist */
    for (i = 0; i < 3; i++)
	peqn[6][i] *= dist;

    /* protrude the selected face */
    switch (prod) {

	case 24:   /* protrude face 1234 */
	    if (type == ARB6) {
		return 1;
	    }
	    if (type == ARB4)
		goto a4toa6;	/* extrude face 234 of ARB4 to make ARB6 */

	    for (i = 0; i < 4; i++) {
		j = i + 4;
		VADD2(larb.pt[j], larb.pt[i], peqn[6]);
	    }
	    break;

	case 6:		/* extrude ARB4 face 123 to make ARB6 */
	case 8:		/* extrude ARB4 face 124 to make ARB6 */
	case 12:	/* extrude ARB4 face 134 to Make ARB6 */
    a4toa6:
	    ext4to6(pt[0], pt[1], pt[2], &larb, peqn);
	    type = ARB6;
	    /* When ARB4→ARB6 extrusion changes the solid type the caller is
	     * responsible for firing ECMD_MENU_REFRESH so the application can
	     * reinstall the appropriate editing menu (e.g. via sedit_menu in
	     * MGED).  The callback is registered and invoked in f_extrude. */
	    break;

	case 1680:   /* protrude face 5678 */
	    for (i = 0; i < 4; i++) {
		j = i + 4;
		VADD2(larb.pt[i], larb.pt[j], peqn[6]);
	    }
	    break;

	case 60:   /* protrude face 1256 */
	case 10:   /* extrude face 125 of ARB6 */
	    VADD2(larb.pt[3], larb.pt[0], peqn[6]);
	    VADD2(larb.pt[2], larb.pt[1], peqn[6]);
	    VADD2(larb.pt[7], larb.pt[4], peqn[6]);
	    VADD2(larb.pt[6], larb.pt[5], peqn[6]);
	    break;

	case 672:	/* protrude face 4378 */
	case 72:	/* extrude face 346 of ARB6 */
	    VADD2(larb.pt[0], larb.pt[3], peqn[6]);
	    VADD2(larb.pt[1], larb.pt[2], peqn[6]);
	    VADD2(larb.pt[5], larb.pt[6], peqn[6]);
	    VADD2(larb.pt[4], larb.pt[7], peqn[6]);
	    break;

	case 252:   /* protrude face 2367 */
	    VADD2(larb.pt[0], larb.pt[1], peqn[6]);
	    VADD2(larb.pt[3], larb.pt[2], peqn[6]);
	    VADD2(larb.pt[4], larb.pt[5], peqn[6]);
	    VADD2(larb.pt[7], larb.pt[6], peqn[6]);
	    break;

	case 160:   /* protrude face 1548 */
	    VADD2(larb.pt[1], larb.pt[0], peqn[6]);
	    VADD2(larb.pt[5], larb.pt[4], peqn[6]);
	    VADD2(larb.pt[2], larb.pt[3], peqn[6]);
	    VADD2(larb.pt[6], larb.pt[7], peqn[6]);
	    break;

	case 120:
	case 180:
	    return 1;

	default:
	    return 1;
    }

    /* redo the plane equations */
    if (rt_arb_calc_planes(&error_msg, &larb, type, peqn, tol)) {
	bu_vls_free(&error_msg);
	return 1;
    }
    bu_vls_free(&error_msg);

    /* copy local copy back to original */
    memcpy((char *)arb, (char *)&larb, sizeof(struct rt_arb_internal));

    return 0;
}


int
arb_permute(struct rt_arb_internal *arb, const char *encoded_permutation, const struct bn_tol *tol)
{
    struct rt_arb_internal larb;		/* local copy of solid */
    struct rt_arb_internal tarb;		/* temporary copy of solid */
    static size_t min_tuple_size[9] = {0, 0, 0, 0, 3, 2, 2, 1, 3};
    int vertex, i, k;
    size_t arglen;
    size_t face_size;	/* # vertices in THE face */
    int uvec[8], svec[11];
    int type;
    const char **p;

    /*
     * The Permutations
     *
     * Each permutation is encoded as an 8-character string,
     * where the ith character specifies which of the current vertices
     * (1 through n for an ARBn) should assume the role of vertex i.
     * Wherever the internal representation of the ARB as an ARB8
     * stores a redundant copy of a vertex, the string contains a '*'.
     */
    static const char *perm4[4][7] = {
	{"123*4***", "124*3***", "132*4***", "134*2***", "142*3***",
	    "143*2***", 0},
	{"213*4***", "214*3***", "231*4***", "234*1***", "241*3***",
	    "243*1***", 0},
	{"312*4***", "314*2***", "321*4***", "324*1***", "341*2***",
	    "342*1***", 0},
	{"412*3***", "413*2***", "421*3***", "423*1***", "431*2***",
	    "432*1***", 0}
    };
    static const char *perm5[5][3] = {
	{"12345***", "14325***", 0},
	{"21435***", "23415***", 0},
	{"32145***", "34125***", 0},
	{"41235***", "43215***", 0},
	{0, 0, 0}
    };
    static const char *perm6[6][3] = {
	{"12345*6*", "15642*3*", 0},
	{"21435*6*", "25631*4*", 0},
	{"34126*5*", "36524*1*", 0},
	{"43216*5*", "46513*2*", 0},
	{"51462*3*", "52361*4*", 0},
	{"63254*1*", "64153*2*", 0}
    };
    static const char *perm7[7][2] = {
	{"1234567*", 0},
	{0, 0},
	{0, 0},
	{"4321576*", 0},
	{0, 0},
	{"6237514*", 0},
	{"7326541*", 0}
    };
    static const char *perm8[8][7] = {
	{"12345678", "12654378", "14325876", "14852376",
	    "15624873", "15842673", 0},
	{"21436587", "21563487", "23416785", "23761485",
	    "26513784", "26731584", 0},
	{"32147658", "32674158", "34127856", "34872156",
	    "37624851", "37842651", 0},
	{"41238567", "41583267", "43218765", "43781265",
	    "48513762", "48731562", 0},
	{"51268437", "51486237", "56218734", "56781234",
	    "58416732", "58761432", 0},
	{"62157348", "62375148", "65127843", "65872143",
	    "67325841", "67852341", 0},
	{"73268415", "73486215", "76238514", "76583214",
	    "78436512", "78563412", 0},
	{"84157326", "84375126", "85147623", "85674123",
	    "87345621", "87654321", 0}
    };
    static int vert_loc[] = {
	/*		-----------------------------
	 *		   Array locations in which
	 *		   the vertices are stored
	 *		-----------------------------
	 *		1   2   3   4   5   6   7   8
	 *		-----------------------------
	 * ARB4 */	0,  1,  2,  4, -1, -1, -1, -1,
	/* ARB5 */	0,  1,  2,  3,  4, -1, -1, -1,
	/* ARB6 */	0,  1,  2,  3,  4,  6, -1, -1,
	/* ARB7 */	0,  1,  2,  3,  4,  5,  6, -1,
	/* ARB8 */	0,  1,  2,  3,  4,  5,  6,  7
    };
#define ARB_VERT_LOC(n, v) vert_loc[((n) - 4) * 8 + (v) - 1]

    RT_ARB_CK_MAGIC(arb);


    /* make a local copy of the solid */
    memcpy((char *)&larb, (char *)arb, sizeof(struct rt_arb_internal));

    /*
     * Find the encoded form of the specified permutation, if it
     * exists.
     */
    arglen = strlen(encoded_permutation);
    if (rt_arb_get_cgtype(&type, arb, tol, uvec, svec) == 0) type = 0;
    if (type < 4 || type > 8) {return 1;}
    if (arglen < min_tuple_size[type]) {return 1;}
    face_size = (type == 4) ? 3 : 4;
    if (arglen > face_size) {return 1;}
    vertex = encoded_permutation[0] - '1';
    if ((vertex < 0) || (vertex >= type)) {return 1;}
    p = (type == 4) ? perm4[vertex] :
	(type == 5) ? perm5[vertex] :
	(type == 6) ? perm6[vertex] :
	(type == 7) ? perm7[vertex] : perm8[vertex];
    for (;; ++p) {
	if (*p == 0) {
	    return 1;
	}
	if (bu_strncmp(*p, encoded_permutation, arglen) == 0)
	    break;
    }

    /*
     * Collect the vertices in the specified order
     */
    for (i = 0; i < 8; ++i) {
	if ((*p)[i] == '*') {
	    VSETALL(tarb.pt[i], 0);
	} else {
	    k = (*p)[i] - '0';
	    VMOVE(tarb.pt[i], larb.pt[ARB_VERT_LOC(type, k)]);
	}
    }

    /*
     * Reinstall the permuted vertices back into the temporary buffer,
     * copying redundant vertices as necessary
     *
     *		-------+-------------------------
     *		 Solid |    Redundant storage
     *		  Type | of some of the vertices
     *		-------+-------------------------
     *		 ARB4  |    3=0, 5=6=7=4
     *		 ARB5  |    5=6=7=4
     *		 ARB6  |    5=4, 7=6
     *		 ARB7  |    7=4
     *		 ARB8  |
     *		-------+-------------------------
     */
    for (i = 0; i < 8; i++) {
	VMOVE(larb.pt[i], tarb.pt[i]);
    }
    switch (type) {
	case ARB4:
	    VMOVE(larb.pt[3], larb.pt[0]);
	    /* fall through */
	case ARB5:
	    VMOVE(larb.pt[5], larb.pt[4]);
	    VMOVE(larb.pt[6], larb.pt[4]);
	    VMOVE(larb.pt[7], larb.pt[4]);
	    break;
	case ARB6:
	    VMOVE(larb.pt[5], larb.pt[4]);
	    VMOVE(larb.pt[7], larb.pt[6]);
	    break;
	case ARB7:
	    VMOVE(larb.pt[7], larb.pt[4]);
	    break;
	case ARB8:
	    break;
	default:
	    {
		return 1;
	    }
    }

    /* copy back to original arb */
    memcpy((char *)arb, (char *)&larb, sizeof(struct rt_arb_internal));

    return 0;
}

int
arb_mirror_face_axis(struct rt_arb_internal *arb, fastf_t peqn[7][4], const int face, const char *axis, const struct bn_tol *tol)
{
    int i, j, k;
    int type;
    int uvec[8], svec[11];
    int pt[4];
    int prod;
    vect_t work;
    struct rt_arb_internal larb;	/* local copy of solid */

    /* check which axis */
    k = -1;
    if (BU_STR_EQUAL(axis, "x"))
	k = 0;
    if (BU_STR_EQUAL(axis, "y"))
	k = 1;
    if (BU_STR_EQUAL(axis, "z"))
	k = 2;
    if (k < 0) {
	return 1;
    }

    work[0] = work[1] = work[2] = 1.0;
    work[k] = -1.0;

    /* make local copy of arb */
    memcpy((char *)&larb, (char *)arb, sizeof(struct rt_arb_internal));

    if (rt_arb_get_cgtype(&type, arb, tol, uvec, svec) == 0) type = 0;

    if (type != ARB8 && type != ARB6) {return 1;}

    if (face > 9999 || (face < 1000 && type != ARB6)) {return 1;}

    if (type == ARB6 && face < 1000) {
	/* 3 point face */
	pt[0] = face / 100;
	i = face - (pt[0]*100);
	pt[1] = i / 10;
	pt[2] = i - (pt[1]*10);
	pt[3] = 1;
    } else {
	pt[0] = face / 1000;
	i = face - (pt[0]*1000);
	pt[1] = i / 100;
	i = i - (pt[1]*100);
	pt[2] = i / 10;
	pt[3] = i - (pt[2]*10);
    }

    /* user can input face in any order - will use product of
     * face points to distinguish faces:
     *    product       face
     *       24         1234 for ARB8
     *     1680         5678 for ARB8
     *      252         2367 for ARB8
     *      160         1548 for ARB8
     *      672         4378 for ARB8
     *       60         1256 for ARB8
     *	     10	         125 for ARB6
     *	     72	         346 for ARB6
     */
    prod = 1;
    for (i = 0; i <= 3; i++) {
	prod *= pt[i];
	pt[i]--;
	if (pt[i] > 7) {
	    return 1;
	}
    }

    /* mirror the selected face */
    switch (prod) {

	case 24:   /* mirror face 1234 */
	    if (type == ARB6) {
		return 1;
	    }
	    for (i = 0; i < 4; i++) {
		j = i + 4;
		VELMUL(larb.pt[j], larb.pt[i], work);
	    }
	    break;

	case 1680:   /* mirror face 5678 */
	    for (i = 0; i < 4; i++) {
		j = i + 4;
		VELMUL(larb.pt[i], larb.pt[j], work);
	    }
	    break;

	case 60:   /* mirror face 1256 */
	case 10:	/* mirror face 125 of ARB6 */
	    VELMUL(larb.pt[3], larb.pt[0], work);
	    VELMUL(larb.pt[2], larb.pt[1], work);
	    VELMUL(larb.pt[7], larb.pt[4], work);
	    VELMUL(larb.pt[6], larb.pt[5], work);
	    break;

	case 672:   /* mirror face 4378 */
	case 72:	/* mirror face 346 of ARB6 */
	    VELMUL(larb.pt[0], larb.pt[3], work);
	    VELMUL(larb.pt[1], larb.pt[2], work);
	    VELMUL(larb.pt[5], larb.pt[6], work);
	    VELMUL(larb.pt[4], larb.pt[7], work);
	    break;

	case 252:   /* mirror face 2367 */
	    VELMUL(larb.pt[0], larb.pt[1], work);
	    VELMUL(larb.pt[3], larb.pt[2], work);
	    VELMUL(larb.pt[4], larb.pt[5], work);
	    VELMUL(larb.pt[7], larb.pt[6], work);
	    break;

	case 160:   /* mirror face 1548 */
	    VELMUL(larb.pt[1], larb.pt[0], work);
	    VELMUL(larb.pt[5], larb.pt[4], work);
	    VELMUL(larb.pt[2], larb.pt[3], work);
	    VELMUL(larb.pt[6], larb.pt[7], work);
	    break;

	case 120:
	case 180:
	    return 1;
	default:
	    return 1;
    }

    /* redo the plane equations */
    {
	struct bu_vls error_msg = BU_VLS_INIT_ZERO;
	if (rt_arb_calc_planes(&error_msg, &larb, type, peqn, tol)) {
	    return 1;
	}
	bu_vls_free(&error_msg);
    }

    /* copy to original */
    memcpy((char *)arb, (char *)&larb, sizeof(struct rt_arb_internal));
    return 0;
}

int
rt_edit_arb_repair(struct bu_vls *log_str, struct rt_db_internal *ip, const struct bn_tol *tol, int argc, const char **argv)
{
    struct rt_arb_internal *arb;
    struct rt_arb_internal repaired_arb;
    int ret;
    struct arb_repair_args {
	int print_help;
	int options_json;
	fastf_t tolerance;
    } args = {0, 0, -1.0};
    static const struct bu_arg_option options[] = {
	BU_ARG_FLAG("h", "help", struct arb_repair_args, print_help, "Print help"),
	BU_ARG_VALUE("t", "tol", struct arb_repair_args, tolerance, BU_ARG_VALUE_NUMBER, BU_ARG_REQUIRED, "distance",
	    "Distance tolerance for snapping vertices"),
	BU_ARG_FLAG(NULL, "options-json", struct arb_repair_args, options_json,
	    "Return JSON of supported options"),
	BU_ARG_OPTION_NULL
    };
    static const struct bu_arg_schema schema = {
	"arb repair", "Repair and canonicalize ARB objects", options, NULL,
	BU_ARG_PARSE_INTERSPERSED, BU_ARG_SCHEMA_CONSTRAINTS(NULL, NULL)
    };

    if (edit_repair_parse_options(log_str, argc, argv, &schema, &args) != BRLCAD_OK)
	return -1;

    if (args.options_json) {
        if (log_str) {
            bu_vls_printf(log_str, "{\"options\":[");
            bu_vls_printf(log_str, "{\"name\":\"tol\",\"type\":\"float\",\"description\":\"Distance tolerance for snapping vertices\"}");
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
	    if (help) bu_free(help, "ARB repair help");
        }
        return -1;
    }

    struct bn_tol default_tol = BN_TOL_INIT_TOL;
    struct bn_tol user_tol = tol ? *tol : default_tol;
    if (args.tolerance > 0.0) {
        user_tol.dist = args.tolerance;
        user_tol.dist_sq = args.tolerance * args.tolerance;
    }

    RT_CK_DB_INTERNAL(ip);
    arb = (struct rt_arb_internal *)ip->idb_ptr;
    RT_ARB_CK_MAGIC(arb);

    ret = rt_arb_repair(&repaired_arb, arb, &user_tol,
			RT_ARB_REPAIR_SNAP_VERTICES | RT_ARB_REPAIR_USE_HULL);
    if (ret >= 0) {
        *arb = repaired_arb;
        if (log_str) {
            bu_vls_printf(log_str, "{\"status\":\"success\",\"message\":\"Successfully repaired ARB8\"}");
        }
        return 0; /* success */
    }

    return -1; /* failure */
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
