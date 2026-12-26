/*                         E D D S P . C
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
/** @file primitives/eddsp.c
 *
 */

#include "common.h"

#include <math.h>
#include <string.h>
#include <sys/stat.h>

#include "vmath.h"
#include "nmg.h"
#include "raytrace.h"
#include "bu/mapped_file.h"
#include "rt/geom.h"
#include "wdb.h"

#include "../edit_private.h"
#include "./dsp.h"

#define ECMD_DSP_FNAME		25056	/* set DSP file name */
#define ECMD_DSP_FSIZE		25057	/* set DSP file size */
#define ECMD_DSP_SCALE_X        25058	/* Scale DSP x size */
#define ECMD_DSP_SCALE_Y        25059	/* Scale DSP y size */
#define ECMD_DSP_SCALE_ALT      25060	/* Scale DSP Altitude size */
/*
 * Toggle the dsp_smooth flag.
 * e_para[0] = 0 to disable, non-zero to enable; e_inpara = 1.
 * (If e_inpara == 0 the current value is toggled.)
 */
#define ECMD_DSP_SET_SMOOTH     25061
/*
 * Switch data source type.
 * e_para[0] = 0 or RT_DSP_SRC_FILE ('f') for file data,
 *             1 or RT_DSP_SRC_OBJ  ('o') for in-database object data.
 * e_inpara = 1.
 */
#define ECMD_DSP_SET_DATASRC    25062

C_DECL void
rt_edit_dsp_set_edit_mode(struct rt_edit *s, int mode)
{
    rt_edit_set_edflag(s, mode);

    switch (mode) {
	case ECMD_DSP_SCALE_X:
	case ECMD_DSP_SCALE_Y:
	case ECMD_DSP_SCALE_ALT:
	    s->edit_mode = RT_PARAMS_EDIT_SCALE;
	    break;
	default:
	    break;
    }

    rt_edit_process(s);

    bu_clbk_t f = NULL;
    void *d = NULL;
    int flag = 1;
    rt_edit_map_clbk_get(&f, &d, s->m, ECMD_EAXES_POS, BU_CLBK_DURING);
    if (f)
	(*f)(0, NULL, d, &flag);
}

static void
dsp_ed(struct rt_edit *s, int arg, int UNUSED(a), int UNUSED(b), void *UNUSED(data))
{
    rt_edit_dsp_set_edit_mode(s, arg);
}

struct rt_edit_menu_item dsp_menu[] = {
    {"DSP MENU", NULL, 0 },
    {"Name", dsp_ed, ECMD_DSP_FNAME },
    {"Set X", dsp_ed, ECMD_DSP_SCALE_X },
    {"Set Y", dsp_ed, ECMD_DSP_SCALE_Y },
    {"Set ALT", dsp_ed, ECMD_DSP_SCALE_ALT },
    {"Toggle Smooth", dsp_ed, ECMD_DSP_SET_SMOOTH },
    {"Set Data Source", dsp_ed, ECMD_DSP_SET_DATASRC },
    { "", NULL, 0 }
};

C_DECL struct rt_edit_menu_item *
rt_edit_dsp_menu_item(const struct bn_tol *UNUSED(tol))
{
    return dsp_menu;
}

/* ------------------------------------------------------------------ */
/* ft_edit_desc descriptor for the Displacement Map primitive          */
/* ------------------------------------------------------------------ */

static const struct rt_edit_param_desc dsp_fname_params[] = {
    {
	"fname",              /* name         */
	"Filename",           /* label        */
	RT_EDIT_PARAM_STRING, /* type         */
	0,                    /* index (unused for STRING) */
	RT_EDIT_PARAM_NO_LIMIT, /* range_min  */
	RT_EDIT_PARAM_NO_LIMIT, /* range_max  */
	NULL,                 /* units        */
	0, NULL, NULL,        /* enum (unused) */
	"dsp_name"            /* prim_field   */
    }
};

static const struct rt_edit_param_desc dsp_scale_x_params[] = {
    {
	"xs",                 /* name         */
	"X Cell Size",        /* label        */
	RT_EDIT_PARAM_SCALAR, /* type         */
	0,                    /* index        */
	1e-10,                /* range_min    */
	RT_EDIT_PARAM_NO_LIMIT, /* range_max  */
	"length",             /* units        */
	0, NULL, NULL,        /* enum (unused) */
	NULL                  /* prim_field   */
    }
};

static const struct rt_edit_param_desc dsp_scale_y_params[] = {
    {
	"ys",                 /* name         */
	"Y Cell Size",        /* label        */
	RT_EDIT_PARAM_SCALAR, /* type         */
	0,                    /* index        */
	1e-10,                /* range_min    */
	RT_EDIT_PARAM_NO_LIMIT, /* range_max  */
	"length",             /* units        */
	0, NULL, NULL,        /* enum (unused) */
	NULL                  /* prim_field   */
    }
};

static const struct rt_edit_param_desc dsp_scale_alt_params[] = {
    {
	"alts",               /* name         */
	"Altitude Scale",     /* label        */
	RT_EDIT_PARAM_SCALAR, /* type         */
	0,                    /* index        */
	1e-10,                /* range_min    */
	RT_EDIT_PARAM_NO_LIMIT, /* range_max  */
	"length",             /* units        */
	0, NULL, NULL,        /* enum (unused) */
	NULL                  /* prim_field   */
    }
};

static const struct rt_edit_param_desc dsp_smooth_params[] = {
    {
	"smooth",             /* name         */
	"Smooth",             /* label        */
	RT_EDIT_PARAM_BOOLEAN, /* type        */
	0,                    /* index        */
	RT_EDIT_PARAM_NO_LIMIT, /* range_min  */
	RT_EDIT_PARAM_NO_LIMIT, /* range_max  */
	NULL,                 /* units        */
	0, NULL, NULL,        /* enum (unused) */
	NULL                  /* prim_field   */
    }
};

/* DSP data source enum: 'f'=102 (file), 'o'=111 (object) */
static const char * const dsp_datasrc_labels[] = { "File", "Object" };
static const int dsp_datasrc_ids[] = { 'f', 'o' };

static const struct rt_edit_param_desc dsp_datasrc_params[] = {
    {
	"datasrc",            /* name         */
	"Data Source",        /* label        */
	RT_EDIT_PARAM_ENUM,   /* type         */
	0,                    /* index        */
	RT_EDIT_PARAM_NO_LIMIT, /* range_min  */
	RT_EDIT_PARAM_NO_LIMIT, /* range_max  */
	NULL,                 /* units        */
	2,                    /* nenum        */
	dsp_datasrc_labels,   /* enum_labels  */
	dsp_datasrc_ids,      /* enum_ids     */
	NULL                  /* prim_field   */
    }
};

static const struct rt_edit_param_desc dsp_fsize_params[] = {
    {
	"xcnt",               /* name         */
	"Width (samples)",    /* label        */
	RT_EDIT_PARAM_INTEGER, /* type        */
	0,                    /* index        */
	1.0,                  /* range_min    */
	RT_EDIT_PARAM_NO_LIMIT, /* range_max  */
	NULL,                 /* units        */
	0, NULL, NULL,        /* enum (unused) */
	"dsp_xcnt"            /* prim_field   */
    },
    {
	"ycnt",               /* name         */
	"Height (samples)",   /* label        */
	RT_EDIT_PARAM_INTEGER, /* type        */
	1,                    /* index        */
	1.0,                  /* range_min    */
	RT_EDIT_PARAM_NO_LIMIT, /* range_max  */
	NULL,                 /* units        */
	0, NULL, NULL,        /* enum (unused) */
	"dsp_ycnt"            /* prim_field   */
    }
};

static const struct rt_edit_cmd_desc dsp_cmds[] = {
    {
	ECMD_DSP_FNAME,       /* cmd_id       */
	RT_EDIT_CMD_NAME(ECMD_DSP_FNAME),       /* name       */
	"Name",               /* label        */
	"data",               /* category     */
	1,                    /* nparam       */
	dsp_fname_params,     /* params       */
	0,                    /* interactive  */
	10                    /* display_order */,
	NULL                  /* req_types */
    },
    {
	ECMD_DSP_SCALE_X,     /* cmd_id       */
	RT_EDIT_CMD_NAME(ECMD_DSP_SCALE_X),     /* name       */
	"Set X",              /* label        */
	"geometry",           /* category     */
	1,                    /* nparam       */
	dsp_scale_x_params,   /* params       */
	1,                    /* interactive  */
	20                    /* display_order */,
	NULL                  /* req_types */
    },
    {
	ECMD_DSP_SCALE_Y,     /* cmd_id       */
	RT_EDIT_CMD_NAME(ECMD_DSP_SCALE_Y),     /* name       */
	"Set Y",              /* label        */
	"geometry",           /* category     */
	1,                    /* nparam       */
	dsp_scale_y_params,   /* params       */
	1,                    /* interactive  */
	30                    /* display_order */,
	NULL                  /* req_types */
    },
    {
	ECMD_DSP_SCALE_ALT,   /* cmd_id       */
	RT_EDIT_CMD_NAME(ECMD_DSP_SCALE_ALT),   /* name       */
	"Set ALT",            /* label        */
	"geometry",           /* category     */
	1,                    /* nparam       */
	dsp_scale_alt_params, /* params       */
	1,                    /* interactive  */
	40                    /* display_order */,
	NULL                  /* req_types */
    },
    {
	ECMD_DSP_SET_SMOOTH,  /* cmd_id       */
	RT_EDIT_CMD_NAME(ECMD_DSP_SET_SMOOTH),  /* name       */
	"Toggle Smooth",      /* label        */
	"geometry",           /* category     */
	1,                    /* nparam       */
	dsp_smooth_params,    /* params       */
	0,                    /* interactive  */
	50                    /* display_order */,
	NULL                  /* req_types */
    },
    {
	ECMD_DSP_FSIZE,       /* cmd_id       */
	RT_EDIT_CMD_NAME(ECMD_DSP_FSIZE),       /* name       */
	"Set File Size",      /* label        */
	"data",               /* category     */
	2,                    /* nparam       */
	dsp_fsize_params,     /* params       */
	0,                    /* interactive  */
	15                    /* display_order */,
	NULL                  /* req_types */
    },
    {
	ECMD_DSP_SET_DATASRC, /* cmd_id       */
	RT_EDIT_CMD_NAME(ECMD_DSP_SET_DATASRC), /* name       */
	"Set Data Source",    /* label        */
	"data",               /* category     */
	1,                    /* nparam       */
	dsp_datasrc_params,   /* params       */
	0,                    /* interactive  */
	20                    /* display_order */,
	NULL                  /* req_types */
    }
};

static const struct rt_edit_prim_desc dsp_prim_desc = {
    "dsp",                /* prim_type    */
    "Displacement Map",   /* prim_label   */
    7,                    /* ncmd         */
    dsp_cmds              /* cmds         */,
    0,                    /* nopt         */
    NULL,                 /* opts         */
    RT_EDIT_CONTROL_GENERATED,
    NULL,
    NULL,
    NULL
};

C_DECL const struct rt_edit_prim_desc *
rt_edit_dsp_edit_desc(void)
{
    return &dsp_prim_desc;
}


C_DECL int
rt_edit_dsp_get_values(struct rt_edit *s, int cmd_id,
	struct rt_edit_cmd_values *result)
{
    if (!s || !result)
	return RT_EDIT_VALUE_ERROR;
    struct rt_dsp_internal *dsp =
	(struct rt_dsp_internal *)s->es_int.idb_ptr;
    RT_DSP_CK_MAGIC(dsp);

    switch (cmd_id) {
	case ECMD_DSP_FNAME:
	    rt_edit_cmd_values_set_string(result, 0,
		bu_vls_cstr(&dsp->dsp_name));
	    return RT_EDIT_VALUE_OK;
	case ECMD_DSP_SCALE_X:
	    rt_edit_cmd_values_set_value(result, 0,
		dsp->dsp_stom[MSX] * s->base2local);
	    return RT_EDIT_VALUE_OK;
	case ECMD_DSP_SCALE_Y:
	    rt_edit_cmd_values_set_value(result, 0,
		dsp->dsp_stom[MSY] * s->base2local);
	    return RT_EDIT_VALUE_OK;
	case ECMD_DSP_SCALE_ALT:
	    rt_edit_cmd_values_set_value(result, 0,
		dsp->dsp_stom[MSZ] * s->base2local);
	    return RT_EDIT_VALUE_OK;
	case ECMD_DSP_SET_SMOOTH:
	    rt_edit_cmd_values_set_value(result, 0,
		dsp->dsp_smooth ? 1.0 : 0.0);
	    return RT_EDIT_VALUE_OK;
	case ECMD_DSP_FSIZE:
	    rt_edit_cmd_values_set_value(result, 0,
		(fastf_t)dsp->dsp_xcnt);
	    rt_edit_cmd_values_set_value(result, 1,
		(fastf_t)dsp->dsp_ycnt);
	    return RT_EDIT_VALUE_OK;
	case ECMD_DSP_SET_DATASRC:
	    rt_edit_cmd_values_set_value(result, 0,
		dsp->dsp_datasrc == RT_DSP_SRC_OBJ ? 1.0 : 0.0);
	    return RT_EDIT_VALUE_OK;
	default:
	    return RT_EDIT_VALUE_UNAVAILABLE;
    }
}

static int
dsp_scale(struct rt_edit *s, struct rt_dsp_internal *dsp, int axis)
{
    mat_t m, scalemat;
    vect_t column, solid_keypoint;
    const int diagonal[] = {MSX, MSY, MSZ};
    const int idx = diagonal[axis];

    RT_DSP_CK_MAGIC(dsp);

    MAT_IDN(m);

    if (s->e_inpara > 0) {
	/* The matrix column gives the current cell dimension in base units. */
	VSET(column, dsp->dsp_stom[axis], dsp->dsp_stom[axis + 4],
	    dsp->dsp_stom[axis + 8]);
	if (NEAR_ZERO(dsp->dsp_stom[15], SMALL_FASTF)) {
	    bu_vls_printf(s->log_str, "ERROR: DSP transform is singular\n");
	    return BRLCAD_ERROR;
	}
	fastf_t current = MAGNITUDE(column) / fabs(dsp->dsp_stom[15]);
	if (current <= SMALL_FASTF) {
	    bu_vls_printf(s->log_str, "ERROR: DSP cell size is zero\n");
	    return BRLCAD_ERROR;
	}
	m[idx] = s->e_para[0] * s->local2base / current;
    } else if (!ZERO(s->es_scale)) {
	m[idx] *= s->es_scale;
	s->es_scale = 0.0;
    }

    MAT4X3PNT(solid_keypoint, dsp->dsp_mtos, s->e_keypoint);
    bn_mat_xform_about_pnt(scalemat, m, solid_keypoint);

    bn_mat_mul(m, dsp->dsp_stom, scalemat);
    MAT_COPY(dsp->dsp_stom, m);
    rt_dsp_update_mtos(dsp);

    return BRLCAD_OK;
}

static int
dsp_edit_scale(struct rt_edit *s, int axis)
{
    if (s->e_inpara > 1) {
	bu_vls_printf(s->log_str, "ERROR: only one argument needed\n");
	return BRLCAD_ERROR;
    }
    fastf_t value = s->e_inpara ? s->e_para[0] : s->es_scale;
    if (!isfinite(value)) {
	bu_vls_printf(s->log_str, "ERROR: DSP scale must be finite\n");
	return BRLCAD_ERROR;
    }
    if (!s->e_inpara && value <= 0.0)
	return BRLCAD_OK;
    if (s->e_inpara && value <= 0.0) {
	bu_vls_printf(s->log_str, "ERROR: DSP size must be positive\n");
	return BRLCAD_ERROR;
    }

    return dsp_scale(s, (struct rt_dsp_internal *)s->es_int.idb_ptr, axis);
}

int
ecmd_dsp_scale_x(struct rt_edit *s)
{
    return dsp_edit_scale(s, X);
}

int
ecmd_dsp_scale_y(struct rt_edit *s)
{
    return dsp_edit_scale(s, Y);
}

int
ecmd_dsp_scale_alt(struct rt_edit *s)
{
    return dsp_edit_scale(s, Z);
}

int
ecmd_dsp_fname(struct rt_edit *s)
{
    struct rt_dsp_internal *dsp =
	(struct rt_dsp_internal *)s->es_int.idb_ptr;
    const char *fname = NULL;
    struct stat stat_buf;
    bu_clbk_t f = NULL;
    void *d = NULL;

    RT_DSP_CK_MAGIC(dsp);

    const char *av[2] = {NULL};
    av[0] = bu_vls_cstr(&dsp->dsp_name);
    rt_edit_map_clbk_get(&f, &d, s->m, ECMD_GET_FILENAME, BU_CLBK_DURING);
    if (f)
	(*f)(1, (const char **)av, d, &fname);

    if (!fname)
	return BRLCAD_OK;

    if (stat(fname, &stat_buf)) {
	bu_vls_printf(s->log_str, "Cannot get status of file %s\n", fname);
	f = NULL; d = NULL;
	rt_edit_map_clbk_get(&f, &d, s->m, ECMD_PRINT_RESULTS, BU_CLBK_DURING);
	if (f)
	    (*f)(0, NULL, d, NULL);
	return BRLCAD_ERROR;
    }

    const uint32_t dims[] = {dsp->dsp_xcnt, dsp->dsp_ycnt};
    if (!edit_file_has_samples(stat_buf.st_size, dims, 2, sizeof(uint16_t))) {
	bu_vls_printf(s->log_str, "File (%s) is too small, adjust the file size parameters first", fname);
	f = NULL; d = NULL;
	rt_edit_map_clbk_get(&f, &d, s->m, ECMD_PRINT_RESULTS, BU_CLBK_DURING);
	if (f)
	    (*f)(0, NULL, d, NULL);
	return BRLCAD_ERROR;
    }
    bu_vls_strcpy(&dsp->dsp_name, fname);

    return BRLCAD_OK;
}

/* File dimensions are sample counts, not lengths in database units. */
static int
ecmd_dsp_fsize(struct rt_edit *s)
{
    struct rt_dsp_internal *dsp =
	(struct rt_dsp_internal *)s->es_int.idb_ptr;
    RT_DSP_CK_MAGIC(dsp);

    if (!s->e_inpara)
	return BRLCAD_OK;
    if (s->e_inpara != 2) {
	bu_vls_printf(s->log_str,
		      "ERROR: two arguments needed (width height)\n");
	return BRLCAD_ERROR;
    }

    uint32_t dims[2];
    if (edit_parse_sample_count(&dims[0], s->e_para[0]) != BRLCAD_OK ||
	edit_parse_sample_count(&dims[1], s->e_para[1]) != BRLCAD_OK) {
	bu_vls_printf(s->log_str,
		      "ERROR: width and height must be positive integers\n");
	return BRLCAD_ERROR;
    }

    if (dsp->dsp_datasrc == RT_DSP_SRC_FILE ||
	dsp->dsp_datasrc == RT_DSP_SRC_V4_FILE) {
	const char *name = bu_vls_cstr(&dsp->dsp_name);
	struct bu_mapped_file *file =
	    s->dbip && s->dbip->dbi_filepath ?
	    bu_open_mapped_file_with_path(s->dbip->dbi_filepath, name, "dsp") :
	    bu_open_mapped_file(name, "dsp");
	if (!file) {
	    bu_vls_printf(s->log_str, "Cannot open DSP data file %s\n",
		bu_vls_cstr(&dsp->dsp_name));
	    return BRLCAD_ERROR;
	}
	int enough = file->buflen <= INTMAX_MAX &&
	    edit_file_has_samples((intmax_t)file->buflen, dims, 2,
		sizeof(uint16_t));
	bu_close_mapped_file(file);
	if (!enough) {
	    bu_vls_printf(s->log_str, "DSP data file is too small for these dimensions\n");
	    return BRLCAD_ERROR;
	}
    }

    dsp->dsp_xcnt = dims[0];
    dsp->dsp_ycnt = dims[1];

    s->e_inpara = 0;
    return BRLCAD_OK;
}

/* With no numeric value, toggle the current smooth-normals setting. */
int
ecmd_dsp_set_smooth(struct rt_edit *s)
{
    struct rt_dsp_internal *dsp =
	(struct rt_dsp_internal *)s->es_int.idb_ptr;
    RT_DSP_CK_MAGIC(dsp);

    if (s->e_inpara >= 1) {
	dsp->dsp_smooth = (unsigned short)(!NEAR_ZERO(s->e_para[0], SMALL_FASTF) ? 1 : 0);
	s->e_inpara = 0;
    } else {
	/* toggle */
	dsp->dsp_smooth = dsp->dsp_smooth ? 0 : 1;
    }
    bu_vls_printf(s->log_str,
	    "ECMD_DSP_SET_SMOOTH: smooth=%u\n", dsp->dsp_smooth);
    return BRLCAD_OK;
}

/* Set the data source type.
 * e_para[0] = RT_DSP_SRC_FILE ('f'=102) or RT_DSP_SRC_OBJ ('o'=111); e_inpara = 1.
 * For convenience accept 0 for RT_DSP_SRC_FILE and 1 for RT_DSP_SRC_OBJ. */
static int
ecmd_dsp_set_datasrc(struct rt_edit *s)
{
    struct rt_dsp_internal *dsp =
	(struct rt_dsp_internal *)s->es_int.idb_ptr;
    RT_DSP_CK_MAGIC(dsp);

    if (s->e_inpara != 1) {
	bu_vls_printf(s->log_str,
		"ERROR: ECMD_DSP_SET_DATASRC: data source type required "
		"(0 or 'f'=file, 1 or 'o'=object)\n");
	return BRLCAD_ERROR;
    }
    fastf_t value = s->e_para[0];
    if (!isfinite(value) || value < 0.0 || value > RT_DSP_SRC_OBJ ||
	value > floor(value)) {
	bu_vls_printf(s->log_str, "ERROR: invalid DSP data source\n");
	return BRLCAD_ERROR;
    }
    int src = (int)value;
    char dsrc;
    if (src == 0 || src == RT_DSP_SRC_FILE)
	dsrc = RT_DSP_SRC_FILE;
    else if (src == 1 || src == RT_DSP_SRC_OBJ)
	dsrc = RT_DSP_SRC_OBJ;
    else {
	bu_vls_printf(s->log_str,
		"ERROR: ECMD_DSP_SET_DATASRC: invalid type %d "
		"(use 0/'f'=file or 1/'o'=object)\n", src);
	s->e_inpara = 0;
	return BRLCAD_ERROR;
    }
    dsp->dsp_datasrc = dsrc;
    s->e_inpara = 0;
    bu_vls_printf(s->log_str,
	    "ECMD_DSP_SET_DATASRC: datasrc='%c'\n", dsp->dsp_datasrc);
    return BRLCAD_OK;
}

C_DECL int
rt_edit_dsp_edit(struct rt_edit *s)
{
    switch (s->edit_flag) {
	case RT_PARAMS_EDIT_SCALE:
	    /* scale the solid uniformly about its vertex point */
	    return edit_sscale(s);
	case RT_PARAMS_EDIT_TRANS:
	    /* translate solid */
	    edit_stra(s);
	    break;
	case RT_PARAMS_EDIT_ROT:
	    /* rot solid about vertex */
	    edit_srot(s);
	    break;
	case ECMD_DSP_SCALE_X:
	    return ecmd_dsp_scale_x(s);
	case ECMD_DSP_SCALE_Y:
	    return ecmd_dsp_scale_y(s);
	case ECMD_DSP_SCALE_ALT:
	    return ecmd_dsp_scale_alt(s);
	case ECMD_DSP_FNAME:
	    if (ecmd_dsp_fname(s) != BRLCAD_OK)
		return -1;
	    break;
	case ECMD_DSP_FSIZE:
	    return ecmd_dsp_fsize(s);
	case ECMD_DSP_SET_SMOOTH:
	    return ecmd_dsp_set_smooth(s);
	case ECMD_DSP_SET_DATASRC:
	    return ecmd_dsp_set_datasrc(s);
	default:
	    return edit_generic(s);
    };

    return 0;
}

C_DECL int
rt_edit_dsp_edit_xy(
	struct rt_edit *s,
	const vect_t mousevec
	)
{
    vect_t pos_view = VINIT_ZERO;       /* Unrotated view space pos */

    switch (s->edit_flag) {
	case RT_PARAMS_EDIT_SCALE:
	case ECMD_DSP_FNAME:
	case ECMD_DSP_FSIZE:
	case ECMD_DSP_SCALE_X:
	case ECMD_DSP_SCALE_Y:
	case ECMD_DSP_SCALE_ALT:
	case ECMD_DSP_SET_SMOOTH:
	case ECMD_DSP_SET_DATASRC:
	    edit_sscale_xy(s, mousevec);
	    return 0;
	case RT_PARAMS_EDIT_TRANS:
	    edit_stra_xy(&pos_view, s, mousevec);
	    break;
	default:
	    return edit_generic_xy(s, mousevec);
    }

    edit_abs_tra(s, pos_view);

    return 0;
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
