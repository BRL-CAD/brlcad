/*                         E D E T O . C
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
/** @file primitives/edeto.c
 *
 */

#include "common.h"

#include "bu/opt.h"

#include <math.h>
#include <string.h>

#include "vmath.h"
#include "nmg.h"
#include "raytrace.h"
#include "rt/geom.h"
#include "wdb.h"

#include "../edit_private.h"

#define ECMD_ETO_ROT_C		21016
#define ECMD_ETO_R		21057
#define ECMD_ETO_RD		21058
#define ECMD_ETO_SCALE_C	21059

/* Keep edited radii safely above the geometric zero tolerance. */
#define ETO_RADIUS_FLOOR (4.0 * SQRT_SMALL_FASTF)

C_DECL void
rt_edit_eto_set_edit_mode(struct rt_edit *s, int mode)
{
    rt_edit_set_edflag(s, mode);

    switch (mode) {
	case ECMD_ETO_R:
	case ECMD_ETO_RD:
	case ECMD_ETO_SCALE_C:
	    s->edit_mode = RT_PARAMS_EDIT_SCALE;
	    break;
	case ECMD_ETO_ROT_C:
	    s->edit_mode = RT_PARAMS_EDIT_ROT;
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
eto_ed(struct rt_edit *s, int arg, int UNUSED(a), int UNUSED(b), void *UNUSED(data))
{
    rt_edit_eto_set_edit_mode(s, arg);
}

struct rt_edit_menu_item eto_menu[] = {
    { "ELL-TORUS MENU", NULL, 0 },
    { "Set r", eto_ed, ECMD_ETO_R },
    { "Set D", eto_ed, ECMD_ETO_RD },
    { "Set C", eto_ed, ECMD_ETO_SCALE_C },
    { "Rotate C", eto_ed, ECMD_ETO_ROT_C },
    { "", NULL, 0 }
};

C_DECL struct rt_edit_menu_item *
rt_edit_eto_menu_item(const struct bn_tol *UNUSED(tol))
{
    return eto_menu;
}

/* ft_edit_desc descriptor for the Elliptical Torus primitive */

static const struct rt_edit_param_desc eto_r_params[] = {
    { "r", "Major Radius", RT_EDIT_PARAM_SCALAR, 0, 1e-10, RT_EDIT_PARAM_NO_LIMIT,
      "length", 0, NULL, NULL, NULL }
};
static const struct rt_edit_param_desc eto_rd_params[] = {
    { "rd", "Tube Radius D", RT_EDIT_PARAM_SCALAR, 0, 1e-10, RT_EDIT_PARAM_NO_LIMIT,
      "length", 0, NULL, NULL, NULL }
};
static const struct rt_edit_param_desc eto_c_params[] = {
    { "c", "Semi-Minor Axis C", RT_EDIT_PARAM_SCALAR, 0, 1e-10, RT_EDIT_PARAM_NO_LIMIT,
      "length", 0, NULL, NULL, NULL }
};
static const struct rt_edit_param_desc eto_rot_deg_params[] = {
    { "rot_xyz", "Rotation X Y Z (deg)", RT_EDIT_PARAM_VECTOR, 0,
      RT_EDIT_PARAM_NO_LIMIT, RT_EDIT_PARAM_NO_LIMIT,
      "degrees", 0, NULL, NULL, NULL }
};

static const struct rt_edit_cmd_desc eto_cmds[] = {
    { ECMD_ETO_R, RT_EDIT_CMD_NAME(ECMD_ETO_R),       "Set r",       "geometry", 1, eto_r_params,       1, 10, NULL },
    { ECMD_ETO_RD, RT_EDIT_CMD_NAME(ECMD_ETO_RD),      "Set D",       "geometry", 1, eto_rd_params,      1, 20, NULL },
    { ECMD_ETO_SCALE_C, RT_EDIT_CMD_NAME(ECMD_ETO_SCALE_C), "Set C",       "geometry", 1, eto_c_params,       1, 30, NULL },
    { ECMD_ETO_ROT_C, RT_EDIT_CMD_NAME(ECMD_ETO_ROT_C),   "Rotate C",    "rotation", 1, eto_rot_deg_params, 1, 40, NULL },
};

static const enum rt_edit_control_class eto_command_controls[] = {
    RT_EDIT_CONTROL_INHERIT,
    RT_EDIT_CONTROL_INHERIT,
    RT_EDIT_CONTROL_INHERIT,
    RT_EDIT_CONTROL_ACTION
};
_Static_assert(sizeof(eto_command_controls) / sizeof(eto_command_controls[0]) ==
    sizeof(eto_cmds) / sizeof(eto_cmds[0]), "eto command controls");

static const struct rt_edit_prim_desc eto_prim_desc = {
    "eto", "Elliptical Torus", 4, eto_cmds,
    0,                    /* nopt         */
    NULL,                 /* opts         */
    RT_EDIT_CONTROL_GENERATED,
    eto_command_controls,
    NULL,
    NULL
};

C_DECL const struct rt_edit_prim_desc *
rt_edit_eto_edit_desc(void)
{
    return &eto_prim_desc;
}


C_DECL int
rt_edit_eto_get_values(struct rt_edit *s, int cmd_id,
	struct rt_edit_cmd_values *result)
{
    if (!s || !result)
	return RT_EDIT_VALUE_ERROR;
    struct rt_eto_internal *eto =
	(struct rt_eto_internal *)s->es_int.idb_ptr;
    RT_ETO_CK_MAGIC(eto);

    switch (cmd_id) {
	case ECMD_ETO_R:
	    rt_edit_cmd_values_set_value(result, 0,
		eto->eto_r * s->base2local);
	    return RT_EDIT_VALUE_OK;
	case ECMD_ETO_RD:
	    rt_edit_cmd_values_set_value(result, 0,
		eto->eto_rd * s->base2local);
	    return RT_EDIT_VALUE_OK;
	case ECMD_ETO_SCALE_C:
	    rt_edit_cmd_values_set_value(result, 0,
		MAGNITUDE(eto->eto_C) * s->base2local);
	    return RT_EDIT_VALUE_OK;
	default:
	    return RT_EDIT_VALUE_UNAVAILABLE;
    }
}

#define V3BASE2LOCAL(_pt) (_pt)[X]*base2local, (_pt)[Y]*base2local, (_pt)[Z]*base2local

C_DECL void
rt_edit_eto_write_params(
	struct bu_vls *p,
       	const struct rt_db_internal *ip,
       	const struct bn_tol *UNUSED(tol),
	fastf_t base2local)
{
    struct rt_eto_internal *eto = (struct rt_eto_internal *)ip->idb_ptr;
    RT_ETO_CK_MAGIC(eto);

    bu_vls_printf(p, "Vertex: %.9f %.9f %.9f\n", V3BASE2LOCAL(eto->eto_V));
    bu_vls_printf(p, "Normal: %.9f %.9f %.9f\n", V3ARGS(eto->eto_N));
    bu_vls_printf(p, "Semi-major axis: %.9f %.9f %.9f\n", V3BASE2LOCAL(eto->eto_C));
    bu_vls_printf(p, "Semi-minor length: %.9f\n", eto->eto_rd * base2local);
    bu_vls_printf(p, "Radius of rotation: %.9f\n", eto->eto_r * base2local);
}

C_DECL int
rt_edit_eto_read_params(
	struct rt_db_internal *ip,
	const char *fc,
	const struct bn_tol *UNUSED(tol),
	fastf_t local2base
	)
{
    struct rt_eto_internal *eto = (struct rt_eto_internal *)ip->idb_ptr;
    RT_ETO_CK_MAGIC(eto);
    struct rt_eto_internal candidate = *eto;
    const struct edit_param_field fields[] = {
	{"Vertex", candidate.eto_V, ELEMENTS_PER_VECT, local2base},
	{"Normal", candidate.eto_N, ELEMENTS_PER_VECT, 1.0},
	{"Semi-major axis", candidate.eto_C, ELEMENTS_PER_VECT, local2base},
	{"Semi-minor length", &candidate.eto_rd, 1, local2base},
	{"Radius of rotation", &candidate.eto_r, 1, local2base}
    };
    if (edit_param_read_fields(fc, fields, sizeof(fields) / sizeof(fields[0])) != BRLCAD_OK ||
	ZERO(MAGNITUDE(candidate.eto_N)))
	return BRLCAD_ERROR;
    VUNITIZE(candidate.eto_N);
    *eto = candidate;
    return BRLCAD_OK;
}

/* scale radius 1 (r) of ETO */
static int
ecmd_eto_r(struct rt_edit *s)
{
    struct rt_eto_internal *eto =
	(struct rt_eto_internal *)s->es_int.idb_ptr;
    fastf_t ch, cv, dh;
    vect_t Nu;

    RT_ETO_CK_MAGIC(eto);
    fastf_t newrad = eto->eto_r * s->es_scale;
    fastf_t c_length = MAGNITUDE(eto->eto_C);
    if (!isfinite(newrad) || !isfinite(c_length) || c_length <= 0.0) {
	bu_vls_printf(s->log_str, "Cannot scale an invalid ETO radius\n");
	return BRLCAD_ERROR;
    }
    if (newrad < SQRT_SMALL_FASTF)
	newrad = ETO_RADIUS_FLOOR;
    VMOVE(Nu, eto->eto_N);
    VUNITIZE(Nu);
    /* get horiz and vert components of C and Rd */
    cv = VDOT(eto->eto_C, Nu);
    ch = sqrt(fmax(0.0, VDOT(eto->eto_C, eto->eto_C) - cv * cv));
    /* angle between C and Nu */
    dh = eto->eto_rd * cv / c_length;
    /* make sure revolved ellipse doesn't overlap itself */

    if (isfinite(ch) && isfinite(dh) && ch <= newrad && dh <= newrad) {
	eto->eto_r = newrad;
	return BRLCAD_OK;
    }
    bu_vls_printf(s->log_str, "ETO major radius is too small for its ellipse\n");
    return BRLCAD_ERROR;
}

/* scale Rd, ellipse semi-minor axis length, of ETO */
static int
ecmd_eto_rd(struct rt_edit *s)
{
    struct rt_eto_internal *eto =
	(struct rt_eto_internal *)s->es_int.idb_ptr;
    fastf_t dh, newrad, work;
    vect_t Nu;

    RT_ETO_CK_MAGIC(eto);
    newrad = eto->eto_rd * s->es_scale;
    work = MAGNITUDE(eto->eto_C);
    if (!isfinite(newrad) || !isfinite(work) || work <= 0.0) {
	bu_vls_printf(s->log_str, "Cannot scale an invalid ETO tube radius\n");
	return BRLCAD_ERROR;
    }
    if (newrad < SQRT_SMALL_FASTF)
	newrad = ETO_RADIUS_FLOOR;
    if (newrad <= work) {
	VMOVE(Nu, eto->eto_N);
	VUNITIZE(Nu);
	dh = newrad * VDOT(eto->eto_C, Nu) / work;
	/* make sure revolved ellipse doesn't overlap itself */
	if (isfinite(dh) && dh <= eto->eto_r) {
	    eto->eto_rd = newrad;
	    return BRLCAD_OK;
	}
    }
    bu_vls_printf(s->log_str, "ETO tube radius exceeds its major axis or radius\n");
    return BRLCAD_ERROR;
}

/* scale vector C */
static int
ecmd_eto_scale_c(struct rt_edit *s)
{
    struct rt_eto_internal *eto =
	(struct rt_eto_internal *)s->es_int.idb_ptr;
    fastf_t ch, cv;
    vect_t Nu, Work;

    RT_ETO_CK_MAGIC(eto);
    fastf_t new_length = s->es_scale * MAGNITUDE(eto->eto_C);
    if (!isfinite(new_length) || new_length <= 0.0) {
	bu_vls_printf(s->log_str, "ETO axis length must be finite and positive\n");
	return BRLCAD_ERROR;
    }
    if (new_length >= eto->eto_rd) {
	VMOVE(Nu, eto->eto_N);
	VUNITIZE(Nu);
	VSCALE(Work, eto->eto_C, s->es_scale);
	/* get horiz and vert comps of C and Rd */
	cv = VDOT(Work, Nu);
	ch = sqrt(fmax(0.0, VDOT(Work, Work) - cv * cv));
	if (isfinite(ch) && ch <= eto->eto_r) {
	    VMOVE(eto->eto_C, Work);
	    return BRLCAD_OK;
	}
    }
    bu_vls_printf(s->log_str, "ETO major axis violates its radius constraints\n");
    return BRLCAD_ERROR;
}

/* rotate ellipse semi-major axis vector */
int
ecmd_eto_rot_c(struct rt_edit *s)
{
    struct rt_eto_internal *eto =
	(struct rt_eto_internal *)s->es_int.idb_ptr;
    mat_t mat;
    mat_t mat1;
    mat_t edit;

    RT_ETO_CK_MAGIC(eto);
    if (s->e_inpara) {
	if (s->e_inpara != 3) {
	    bu_vls_printf(s->log_str, "ERROR: three arguments needed\n");
	    s->e_inpara = 0;
	    return BRLCAD_ERROR;
	}

	static mat_t invsolr;
	/*
	 * Keyboard parameters:  absolute x, y, z rotations,
	 * in degrees.  First, cancel any existing rotations,
	 * then perform new rotation
	 */
	bn_mat_inv(invsolr, s->acc_rot_sol);

	/* Build completely new rotation change */
	MAT_IDN(s->model_changes);
	bn_mat_angles(s->model_changes,
		s->e_para[0],
		s->e_para[1],
		s->e_para[2]);
	/* Borrow s->incr_change matrix here */
	bn_mat_mul(s->incr_change, s->model_changes, invsolr);
	MAT_COPY(s->acc_rot_sol, s->model_changes);

	/* Apply new rotation to solid */
	/* Clear out solid rotation */
	MAT_IDN(s->model_changes);
    } else {
	/* Apply incremental changes already in s->incr_change */
    }

    if (s->mv_context) {
	/* calculate rotations about keypoint */
	bn_mat_xform_about_pnt(edit, s->incr_change, s->e_keypoint);

	/* We want our final matrix (mat) to xform the original solid
	 * to the position of this instance of the solid, perform the
	 * current edit operations, then xform back.
	 * mat = s->e_invmat * edit * s->e_mat
	 */
	bn_mat_mul(mat1, edit, s->e_mat);
	bn_mat_mul(mat, s->e_invmat, mat1);

	vect_t C_tmp;
	VMOVE(C_tmp, eto->eto_C);
	MAT4X3VEC(eto->eto_C, mat, C_tmp);
    } else {
	vect_t C_tmp;
	VMOVE(C_tmp, eto->eto_C);
	MAT4X3VEC(eto->eto_C, s->incr_change, C_tmp);
    }

    MAT_IDN(s->incr_change);

    return 0;
}

static int
rt_edit_eto_pscale(struct rt_edit *s)
{
    struct rt_eto_internal *eto = (struct rt_eto_internal *)s->es_int.idb_ptr;
    RT_ETO_CK_MAGIC(eto);
    if (!s->e_inpara && ZERO(s->es_scale))
	return BRLCAD_OK;

    fastf_t current;
    switch (s->edit_flag) {
	case ECMD_ETO_R:
	    current = eto->eto_r;
	    break;
	case ECMD_ETO_RD:
	    current = eto->eto_rd;
	    break;
	case ECMD_ETO_SCALE_C:
	    current = MAGNITUDE(eto->eto_C);
	    break;
	default:
	    return BRLCAD_ERROR;
    }
    if (edit_prepare_length_scale(s, current) != BRLCAD_OK)
	return BRLCAD_ERROR;

    switch (s->edit_flag) {
	case ECMD_ETO_R:
	    return ecmd_eto_r(s);
	case ECMD_ETO_RD:
	    return ecmd_eto_rd(s);
	case ECMD_ETO_SCALE_C:
	    return ecmd_eto_scale_c(s);
    }
    return BRLCAD_ERROR;
}

C_DECL int
rt_edit_eto_edit(struct rt_edit *s)
{
    switch (s->edit_flag) {
	case ECMD_ETO_R:
	case ECMD_ETO_RD:
	case ECMD_ETO_SCALE_C:
	    return rt_edit_eto_pscale(s);
	case ECMD_ETO_ROT_C:
	    return ecmd_eto_rot_c(s);
	default:
	    return edit_generic(s);
    }
}

C_DECL int
rt_edit_eto_edit_xy(
        struct rt_edit *s,
        const vect_t mousevec
        )
{
    vect_t pos_view = VINIT_ZERO;       /* Unrotated view space pos */

    switch (s->edit_flag) {
        case RT_PARAMS_EDIT_SCALE:
	case ECMD_ETO_ROT_C:
	case ECMD_ETO_R:
	case ECMD_ETO_RD:
	case ECMD_ETO_SCALE_C:
	    edit_sscale_xy(s, mousevec);
	    return 0;
	case RT_PARAMS_EDIT_TRANS:
	    edit_stra_xy(&pos_view, s, mousevec);
	    edit_abs_tra(s, pos_view);
            return 0;
        default:
            return edit_generic_xy(s, mousevec);
    }
}


int
rt_edit_eto_repair(struct bu_vls *log_str, struct rt_db_internal *ip, const struct bn_tol *tol, int argc, const char **argv)
{
    struct rt_eto_internal *eto;

    int options_json = 0;
    int print_help = 0;

    struct bu_opt_desc d[3];
    BU_OPT(d[0], "h", "help", "", NULL, &print_help, "Print help");
    BU_OPT(d[1], "", "options-json", "", NULL, &options_json, "Return JSON of supported options");
    BU_OPT_NULL(d[2]);

    if (edit_repair_parse_options(log_str, argc, argv, d) != BRLCAD_OK)
        return -1;

    if (options_json) {
        if (log_str) {
            bu_vls_printf(log_str, "{\"options\":[]}");
        }
        return 1;
    }

    if (print_help) {
        if (log_str) {
            char *option_help = bu_opt_describe(d, NULL);
            bu_vls_printf(log_str, "{\"status\":\"help\",\"message\":\"Options:\\n%s\"}", option_help ? option_help : "");
            if (option_help) bu_free(option_help, "help str");
        }
        return -1;
    }

    RT_CK_DB_INTERNAL(ip);
    eto = (struct rt_eto_internal *)ip->idb_ptr;
    RT_ETO_CK_MAGIC(eto);

    if (!tol) {
        static const struct bn_tol default_tol = BN_TOL_INIT_TOL;
        tol = &default_tol;
    }

    /* N describes a direction.  Changing the inclination of C changes
     * the swept ellipse, so only normalize N and validate a trial copy. */
    struct rt_eto_internal trial = *eto;
    struct rt_db_internal candidate = *ip;
    struct bu_vls issues = BU_VLS_INIT_ZERO;
    fastf_t mag_n = MAGNITUDE(trial.eto_N);
    if (!isfinite(mag_n) || mag_n <= SQRT_SMALL_FASTF ||
	VINVALID(trial.eto_C) || VINVALID(trial.eto_V) ||
	!isfinite(trial.eto_r) || !isfinite(trial.eto_rd)) {
	if (log_str)
	    bu_vls_printf(log_str, "{\"status\":\"error\",\"message\":\"Invalid ETO geometry or normal\"}");
	return -1;
    }

    int normalize = !NEAR_EQUAL(MAGSQ(trial.eto_N), 1.0, tol->dist);
    if (normalize)
	VSCALE(trial.eto_N, trial.eto_N, 1.0 / mag_n);
    candidate.idb_ptr = &trial;
    int invalid = OBJ[ID_ETO].ft_validate(&issues, &candidate, tol);
    if (invalid && log_str)
	bu_vls_printf(log_str, "{\"status\":\"error\",\"issues\":%s}", bu_vls_cstr(&issues));
    bu_vls_free(&issues);
    if (invalid)
	return -1;
    if (!normalize) {
	if (log_str)
	    bu_vls_printf(log_str, "{\"status\":\"success\",\"message\":\"No ETO repair needed\"}");
	return 1;
    }
    VMOVE(eto->eto_N, trial.eto_N);
    if (log_str)
	bu_vls_printf(log_str, "{\"status\":\"success\",\"message\":\"Normalized ETO normal\"}");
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
