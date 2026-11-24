/*                       E D I T . C P P
 * BRL-CAD
 *
 * Copyright (c) 2008-2026 United States Government as represented by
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
/** @file libged/edit.cpp
 *
 *  Command line geometry editing.
 */

#include "common.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <stdlib.h>
#include <ctype.h>
#include <string.h>

#include "./uri.hh"

#include "bu/cmd.h"
#include "bu/arg.h"
#include "bn/rand.h"
#include "rt/db4.h"
#include "rt/edit.h"
#include "rt/primitives/arb8.h"
#include "rt/primitives/tgc.h"

#include "ged/db_index.h"
#include "ged/selection.h"
#include "../ged_private.h"
#include "../dbi.h"
#include "./ged_edit.h"


/* ------------------------------------------------------------------ *
 * Helpers: build a ged_edit_geom_spec from a URI-parsed token
 * ------------------------------------------------------------------ */

/**
 * Attempt to resolve argv[i] as a geometry specifier via the database index.
 * Fills *spec and returns true on success, false if the token does not
 * resolve to any known database object.
 *
 * Handles:
 *   "."         — batch marker (each object acts as its own reference)
 *   "name#frag" — URI with fragment (e.g. vertex key)
 *   "name?q"    — URI with query (e.g. wildcard feature set)
 *   "path"      — bare name or slash-separated path
 */
static bool
_resolve_geom_spec(ged_edit_geom_spec &spec, const char *token,
		   struct ged *gedp)
{
    spec.raw = token;
    spec.is_batch = false;
    spec.dp = RT_DIR_NULL;

    /* Batch marker */
    if (BU_STR_EQUAL(token, ".")) {
	spec.is_batch = true;
	/* Batch marker is valid without a db lookup */
	return true;
    }

    /* Try URI parse: prefix with "g:" so the class sees a scheme */
    std::string path_str;
    try {
	uri obj_uri(std::string("g:") + std::string(token));
	path_str = obj_uri.get_path();

	if (obj_uri.get_fragment().length() > 0)
	    spec.fragment = obj_uri.get_fragment();
	if (obj_uri.get_query().length() > 0)
	    spec.query = obj_uri.get_query();

	if (path_str.empty())
	    path_str = token;

    } catch (const std::invalid_argument &) {
	path_str = token;
    }

    spec.path = path_str;

    /* Use indexed resolution when available so combination instances resolve
     * precisely.  Otherwise retain the plain directory lookup fallback for
     * contexts without an index service. */
    if (ged_db_index_available(gedp)) {
	size_t path_len = ged_db_index_path_resolve(gedp, path_str.c_str(),
	    NULL, 0);
	if (!path_len)
	    return false;

	spec.hashes.resize(path_len);
	(void)ged_db_index_path_resolve(gedp, path_str.c_str(),
	    spec.hashes.data(), spec.hashes.size());

	struct ged_db_index_record record;
	if (ged_db_index_record_get(gedp, spec.hashes.back(), &record))
	    spec.dp = record.dp;

	return spec.dp != RT_DIR_NULL;
    }

    /* No index backend: plain directory lookup against gedp->dbip.
     * Only bare names are reliably resolvable; for slash-paths we use
     * the last component as a best-effort lookup. */
    {
	std::string bare = path_str;
	std::string::size_type slash = bare.rfind('/');
	if (slash != std::string::npos)
	    bare = bare.substr(slash + 1);

	struct directory *dp = db_lookup(gedp->dbip, bare.c_str(), LOOKUP_QUIET);
	if (dp == RT_DIR_NULL)
	    return false;

	spec.dp = dp;
	/* Use the directory address as a stand-in hash */
	spec.hashes.push_back((unsigned long long)(uintptr_t)dp);
	return true;
    }
}


static std::vector<std::string>
_edit_selected_paths(struct ged *gedp)
{
    std::vector<std::string> paths;
    struct bu_vls selected = BU_VLS_INIT_ZERO;

    (void)ged_selection_list_paths(gedp, NULL, &selected);
    const char *selected_str = bu_vls_cstr(&selected);
    const char *start = selected_str;
    for (const char *current = selected_str; ; current++) {
	if (*current == '\n' || *current == '\r' || *current == '\0') {
	    if (current > start)
		paths.push_back(std::string(start, (size_t)(current - start)));
	    if (*current == '\0')
		break;
	    start = current + 1;
	}
    }

    bu_vls_free(&selected);
    return paths;
}


/* ================================================================== *
 * Phase 2 helpers
 * ================================================================== */

/**
 * Initialise a minimal stack-allocated bview for scripted (CLI) rt_edit
 * operations.  Only the fields accessed by edit_srot/edit_stra/edit_sscale
 * are set; nothing is heap-allocated so no cleanup is required.
 */
static void
_edit_cli_view_init(struct bview *v)
{
    memset(v, 0, sizeof(*v));
    v->magic            = BV_MAGIC;
    v->gv_scale         = 1.0;
    v->gv_rotate_about  = 'k';   /* rotate about keypoint — no view matrices needed */
    v->gv_coord         = 'm';   /* model-space coordinates */
    MAT_IDN(v->gv_model2view);
    MAT_IDN(v->gv_view2model);
    MAT_IDN(v->gv_rotation);
    MAT_IDN(v->gv_center);
}

static int
_parse_ged_edit_opt(struct bu_vls *msg, const char *arg, void *set_var)
{
    if (!arg || !arg[0]) {
	if (msg)
	    bu_vls_printf(msg, "edit option must be key=value\n");
	return -1;
    }
    if (!set_var)
	return 0;

    std::vector<std::pair<std::string, std::string>> *opts =
        (std::vector<std::pair<std::string, std::string>> *)set_var;
    std::string value(arg);
    size_t pos = value.find('=');
    if (pos == std::string::npos) {
	opts->push_back(std::make_pair(value, "1"));
    } else {
        opts->push_back(std::make_pair(value.substr(0, pos), value.substr(pos + 1)));
    }
    return 0;
}


/**
 * Return the world-space keypoint of a named top-level primitive by
 * loading the geometry and calling OBJ[type].ft_keypoint() directly,
 * which is cheaper than constructing and destroying an rt_edit session.
 * Falls back to (0,0,0) for primitives that have no ft_keypoint handler.
 */
static int
_edit_get_obj_keypoint(point_t *kp, const char *name, struct ged *gedp)
{
    struct directory *dp = db_lookup(gedp->dbip, name, LOOKUP_QUIET);
    if (dp == RT_DIR_NULL)
	return BRLCAD_ERROR;

    struct rt_db_internal ip;
    RT_DB_INTERNAL_INIT(&ip);
    if (rt_db_get_internal(&ip, dp, gedp->dbip, bn_mat_identity) < 0)
	return BRLCAD_ERROR;

    VSETALL(*kp, 0.0);

    if (OBJ[ip.idb_type].ft_keypoint) {
	struct bn_tol tol = BN_TOL_INIT_TOL;
	OBJ[ip.idb_type].ft_keypoint(kp, NULL, bn_mat_identity, &ip, &tol);
    }

    rt_db_free_internal(&ip);
    return BRLCAD_OK;
}


/**
 * Apply a scripted edit through the authoritative path session.
 *
 *   1. Join the path session or create one from the on-disk geometry.
 *   2. Install a minimal CLI bview so edit_srot() resolves its rotate-about
 *      axis without dereferencing a null vp.
 *   3. Run do_edit(s); return early on error.
 *   4. Commit normal edits; retain -i edits for later clients.
 */
static int
_edit_xform_apply(struct ged_edit_ctx *ctx,
		  std::function<int(struct rt_edit *)> do_edit)
{
    struct ged *gedp = ctx->gedp;
    struct directory *dp = ctx->dp;

    if (!gedp || !dp)
	return BRLCAD_ERROR;

    struct db_full_path dfp;
    db_full_path_init(&dfp);

    if (!ctx->geom_specs.empty() && !ctx->geom_specs[0].path.empty()) {
	if (db_string_to_path(&dfp, gedp->dbip,
		ctx->geom_specs[0].path.c_str()) < 0) {
	    db_free_full_path(&dfp);
	    return BRLCAD_ERROR;
	}
    } else {
	db_add_node_to_full_path(&dfp, dp);
    }

    char *path_string = db_path_to_string(&dfp);
    const std::string session_path = path_string ? path_string : "";
    if (path_string)
	bu_free(path_string, "edit session path");
    if (session_path.empty()) {
	db_free_full_path(&dfp);
	return BRLCAD_ERROR;
    }

    ged_edit_session_ref session = GED_EDIT_SESSION_REF_NULL;
    const enum ged_edit_status found = ged_edit_session_default_get(gedp,
	session_path.c_str(), GED_EDIT_TARGET_OBJECT, 0, &session);
    const bool created = found == GED_EDIT_NOT_FOUND;
    if (found != GED_EDIT_OK && !created) {
	db_free_full_path(&dfp);
	return BRLCAD_ERROR;
    }
    if (created) {
	const enum ged_edit_status begun = ged_edit_session_default_get(gedp,
	    session_path.c_str(), GED_EDIT_TARGET_OBJECT, 1, &session);
	if (begun != GED_EDIT_OK) {
	    if (begun == GED_EDIT_CONFLICT)
		bu_vls_printf(gedp->ged_result_str,
		    "edit: another occurrence of this object is already being edited\n");
	    db_free_full_path(&dfp);
	    return BRLCAD_ERROR;
	}
    }

    struct rt_edit *s = ged_edit_buf_get(gedp, &dfp);
    if (!s) {
	if (created)
	    (void)ged_edit_session_cancel(gedp, session);
	db_free_full_path(&dfp);
	return BRLCAD_ERROR;
    }

    /* Apply any dynamic options passed from the command line */
    for (const auto& opt : ctx->options) {
	rt_edit_set_opt(s, opt.first.c_str(), opt.second.c_str());
    }

    /* Temporarily install a minimal CLI bview (stack-allocated) */
    struct bview cli_v;
    _edit_cli_view_init(&cli_v);
    struct bview *saved_vp = s->vp;
    s->vp = &cli_v;

    int ret = do_edit(s);

    s->vp = saved_vp;

    if (ret != BRLCAD_OK) {
	if (created)
	    (void)ged_edit_session_cancel(gedp, session);
	db_free_full_path(&dfp);
	return BRLCAD_ERROR;
    }

    ged_edit_buf_notify_update(gedp, &dfp, s->edit_flag);

    db_free_full_path(&dfp);
    if (ctx->flag_i)
	return BRLCAD_OK;
    return ged_edit_session_commit(gedp, session) == GED_EDIT_OK ?
	BRLCAD_OK : BRLCAD_ERROR;
}


static enum ged_edit_session_target
_edit_ctx_target(const struct ged_edit_ctx *ctx)
{
    return ctx && ctx->occurrence ? GED_EDIT_TARGET_OCCURRENCE :
	GED_EDIT_TARGET_OBJECT;
}


static int
_edit_occurrence_xform_apply(struct ged_edit_ctx *ctx,
	std::function<int(const point_t, mat_t)> build_world_change)
{
    if (!ctx || !ctx->gedp || ctx->geom_specs.empty() ||
	ctx->geom_specs[0].path.empty() || !build_world_change)
	return BRLCAD_ERROR;

    struct ged *gedp = ctx->gedp;
    const char *path = ctx->geom_specs[0].path.c_str();
    ged_edit_session_ref session = GED_EDIT_SESSION_REF_NULL;
    const enum ged_edit_status found = ged_edit_session_default_get(gedp,
	path, GED_EDIT_TARGET_OCCURRENCE, 0, &session);
    const bool created = found == GED_EDIT_NOT_FOUND;
    if (found != GED_EDIT_OK && !created)
	return BRLCAD_ERROR;
    if (created && ged_edit_session_default_get(gedp, path,
	    GED_EDIT_TARGET_OCCURRENCE, 1, &session) != GED_EDIT_OK)
	return BRLCAD_ERROR;

    struct db_full_path full_path;
    db_full_path_init(&full_path);
    if (db_string_to_path(&full_path, gedp->dbip, path) != 0 ||
	full_path.fp_len < 2) {
	if (created)
	    (void)ged_edit_session_cancel(gedp, session);
	db_free_full_path(&full_path);
	return BRLCAD_ERROR;
    }

    mat_t parent = MAT_INIT_IDN;
    if (full_path.fp_len > 2 && !db_path_to_mat(gedp->dbip, &full_path,
	    parent, (int)full_path.fp_len - 2)) {
	if (created)
	    (void)ged_edit_session_cancel(gedp, session);
	db_free_full_path(&full_path);
	return BRLCAD_ERROR;
    }
    db_free_full_path(&full_path);

    mat_t arc;
    if (ged_edit_session_occurrence_matrix_get(gedp, session, arc) !=
	GED_EDIT_OK) {
	if (created)
	    (void)ged_edit_session_cancel(gedp, session);
	return BRLCAD_ERROR;
    }

    mat_t model;
    bn_mat_mul(model, parent, arc);
    point_t origin = VINIT_ZERO;
    point_t model_origin = VINIT_ZERO;
    MAT4X3PNT(model_origin, model, origin);

    mat_t world_change = MAT_INIT_IDN;
    if (build_world_change(model_origin, world_change) != BRLCAD_OK) {
	if (created)
	    (void)ged_edit_session_cancel(gedp, session);
	return BRLCAD_ERROR;
    }

    mat_t parent_inverse;
    if (!bn_mat_inverse(parent_inverse, parent)) {
	if (created)
	    (void)ged_edit_session_cancel(gedp, session);
	return BRLCAD_ERROR;
    }
    mat_t parent_local_change;
    mat_t temporary;
    bn_mat_mul(temporary, world_change, parent);
    bn_mat_mul(parent_local_change, parent_inverse, temporary);
    mat_t updated_arc;
    bn_mat_mul(updated_arc, parent_local_change, arc);

    if (ged_edit_session_occurrence_matrix_set(gedp, session, updated_arc) !=
	GED_EDIT_OK) {
	if (created)
	    (void)ged_edit_session_cancel(gedp, session);
	return BRLCAD_ERROR;
    }
    if (ctx->flag_i)
	return BRLCAD_OK;
    return ged_edit_session_commit(gedp, session) == GED_EDIT_OK ?
	BRLCAD_OK : BRLCAD_ERROR;
}


/* ================================================================== *
 * Subcommand implementations
 * ================================================================== */

/* Forward declaration — full definition appears after cmd_tra (below) */
static int _parse_pos_or_obj(point_t *pos, const char **argv, int argc, struct ged *gedp);


/* Generic edit operations are executed by the established C++ handlers, but
 * their public syntax is described with ordinary native schemas.  Keep the
 * union-valued reference arguments visible as explicit forms: the executor
 * accepts an object/self reference or one through three numeric components. */
static size_t
edit_reference_token_count(size_t available, const char **argv)
{
    fastf_t value;
    size_t count = 0;

    if (!available || !argv || !argv[0])
	return 0;
    if (BU_STR_EQUAL(argv[0], ".") ||
	!bu_arg_number_from_str(NULL, &value, argv[0]))
	return 1;
    while (count < available && count < 3 && argv[count] &&
	bu_arg_number_from_str(NULL, &value, argv[count]))
	count++;
    return count;
}


static const struct bu_arg_variant edit_reference_variants[] = {
    BU_ARG_VARIANT("reference", "number|object", 1,
	"One scalar or database-object keypoint reference"),
    BU_ARG_VARIANT("plane", "x y", 2,
	"Two separate numeric components"),
    BU_ARG_VARIANT("point", "x y z", 3,
	"Three separate numeric components"),
    BU_ARG_VARIANT_NULL
};
static const struct bu_arg_shape edit_reference_shape =
    BU_ARG_SHAPE(BU_ARG_SHAPE_CUSTOM, 1, 3,
	"one object reference or one through three finite coordinates",
	edit_reference_token_count, edit_reference_variants);
static const struct bu_arg_variant edit_self_reference_variants[] = {
    BU_ARG_VARIANT("reference", "number|object|.", 1,
	"One scalar, database-object keypoint, or current-object reference"),
    BU_ARG_VARIANT("plane", "x y", 2,
	"Two separate numeric components"),
    BU_ARG_VARIANT("point", "x y z", 3,
	"Three separate numeric components"),
    BU_ARG_VARIANT_NULL
};
static const struct bu_arg_shape edit_self_reference_shape =
    BU_ARG_SHAPE(BU_ARG_SHAPE_CUSTOM, 1, 3,
	"one object/self reference or one through three finite coordinates",
	edit_reference_token_count, edit_self_reference_variants);
static const struct bu_arg_variant edit_angle_variants[] = {
    BU_ARG_VARIANT("single", "angle", 1, "One axis or default-Z angle"),
    BU_ARG_VARIANT("pair", "x y", 2, "Two Euler angle components"),
    BU_ARG_VARIANT("triple", "x y z", 3, "Three Euler angle components"),
    BU_ARG_VARIANT_NULL
};
static const struct bu_arg_shape edit_angle_shape =
    BU_ARG_SHAPE(BU_ARG_SHAPE_TOKEN_SEQUENCE, 1, 3,
	"one through three finite angle components", NULL,
	edit_angle_variants);
static const struct bu_arg_variant edit_factor_variants[] = {
    BU_ARG_VARIANT("uniform", "factor", 1, "One uniform scale factor"),
    BU_ARG_VARIANT("per-axis", "x y z", 3,
	"Three separate per-axis scale factors"),
    BU_ARG_VARIANT_NULL
};
static const struct bu_arg_shape edit_factor_shape =
    BU_ARG_SHAPE(BU_ARG_SHAPE_TOKEN_SEQUENCE, 1, 3,
	"one uniform or three per-axis factors", NULL,
	edit_factor_variants);

static const struct bu_arg_option edit_translate_options[] = {
    BU_ARG_UNBOUND("a", NULL, "absolute", BU_ARG_VALUE_FLAG, BU_ARG_NONE, NULL, "Use absolute coordinates", NULL),
    BU_ARG_UNBOUND("r", NULL, "relative", BU_ARG_VALUE_FLAG, BU_ARG_NONE, NULL, "Use relative coordinates (default)", NULL),
    BU_ARG_UNBOUND("x", NULL, "x", BU_ARG_VALUE_FLAG, BU_ARG_NONE, NULL, "Constrain translation to X", NULL),
    BU_ARG_UNBOUND("y", NULL, "y", BU_ARG_VALUE_FLAG, BU_ARG_NONE, NULL, "Constrain translation to Y", NULL),
    BU_ARG_UNBOUND("z", NULL, "z", BU_ARG_VALUE_FLAG, BU_ARG_NONE, NULL, "Constrain translation to Z", NULL),
    BU_ARG_UNBOUND("n", NULL, "natural-origin", BU_ARG_VALUE_FLAG, BU_ARG_NONE, NULL, "Use the natural origin", NULL),
    BU_ARG_UNBOUND("k", NULL, "keypoint", BU_ARG_VALUE_RAW, BU_ARG_REQUIRED,
	"FROM", "Set the source reference", &edit_self_reference_shape),
    BU_ARG_OPTION_NULL
};
static const struct bu_arg_operand edit_translate_operands[] = {
    BU_ARG_OPERAND_SHAPED("destination", BU_ARG_VALUE_RAW, 1, 3, NULL,
	"Destination coordinates, object keypoint, or current object", NULL,
	&edit_self_reference_shape),
    BU_ARG_OPERAND_NULL
};
static const char * const edit_translate_mode_options[] = {
    "absolute", "relative", NULL
};
static const struct bu_arg_constraint edit_translate_constraints[] = {
    BU_ARG_CONSTRAINT(BU_ARG_CONSTRAINT_OPTION_COUNT, BU_ARG_CONDITION_ALWAYS, edit_translate_mode_options, 0, 1,
	"choose at most one translation mode"),
    BU_ARG_CONSTRAINT_NULL
};
static const struct bu_arg_schema edit_translate_schema =
    BU_ARG_SCHEMA_EXTERNAL("translate", "Translate a primitive or combination instance",
	edit_translate_options, edit_translate_operands, BU_ARG_PARSE_INTERSPERSED,
	NULL, edit_translate_constraints, NULL);

static const struct bu_arg_operand edit_tra_operands[] = {
    BU_ARG_OPERAND_SHAPED("translation", BU_ARG_VALUE_RAW, 1, 3, NULL,
	"Relative XYZ translation", "ged.vector_group", &bu_arg_vector3_shape),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_schema edit_tra_schema =
    BU_ARG_SCHEMA("tra", "Apply a relative XYZ translation", NULL,
	edit_tra_operands, BU_ARG_PARSE_STOP_AT_FIRST_OPERAND,
	BU_ARG_SCHEMA_META(NULL, NULL, NULL, NULL));

static const struct bu_arg_option edit_rotate_options[] = {
    BU_ARG_UNBOUND("R", NULL, "radians", BU_ARG_VALUE_FLAG, BU_ARG_NONE, NULL, "Interpret angles as radians", NULL),
    BU_ARG_UNBOUND("x", NULL, "x", BU_ARG_VALUE_FLAG, BU_ARG_NONE, NULL, "Constrain rotation to X", NULL),
    BU_ARG_UNBOUND("y", NULL, "y", BU_ARG_VALUE_FLAG, BU_ARG_NONE, NULL, "Constrain rotation to Y", NULL),
    BU_ARG_UNBOUND("z", NULL, "z", BU_ARG_VALUE_FLAG, BU_ARG_NONE, NULL, "Constrain rotation to Z", NULL),
    BU_ARG_UNBOUND("o", NULL, "override", BU_ARG_VALUE_FLAG, BU_ARG_NONE, NULL, "Override the axis constraint", NULL),
    BU_ARG_UNBOUND("n", NULL, "natural-origin", BU_ARG_VALUE_FLAG, BU_ARG_NONE, NULL, "Use the natural origin", NULL),
    BU_ARG_UNBOUND("k", NULL, "axis-from", BU_ARG_VALUE_RAW, BU_ARG_REQUIRED,
	"FROM", "Set an axis or angle source reference", &edit_reference_shape),
    BU_ARG_UNBOUND("a", NULL, "axis-to", BU_ARG_VALUE_RAW, BU_ARG_REQUIRED,
	"TO", "Set an absolute axis or angle destination", &edit_reference_shape),
    BU_ARG_UNBOUND("r", NULL, "axis-relative", BU_ARG_VALUE_RAW, BU_ARG_REQUIRED,
	"TO", "Set a relative axis or angle destination", &edit_reference_shape),
    BU_ARG_UNBOUND("c", NULL, "center", BU_ARG_VALUE_RAW, BU_ARG_REQUIRED,
	"CENTER", "Set the rotation center", &edit_self_reference_shape),
    BU_ARG_UNBOUND("O", NULL, "angle-origin", BU_ARG_VALUE_RAW, BU_ARG_REQUIRED,
	"ORIGIN", "Set the angle origin", &edit_reference_shape),
    BU_ARG_UNBOUND("d", NULL, "degrees", BU_ARG_VALUE_NUMBER, BU_ARG_REQUIRED,
	"ANGLE", "Set an explicit rotation angle", NULL),
    BU_ARG_OPTION_NULL
};
static const struct bu_arg_operand edit_rotate_operands[] = {
    BU_ARG_OPERAND_SHAPED("angle", BU_ARG_VALUE_NUMBER, 0, 3, NULL,
	"Zero through three Euler or axis-angle values", NULL,
	&edit_angle_shape),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_schema edit_rotate_schema =
    BU_ARG_SCHEMA_EXTERNAL("rotate", "Rotate a primitive or combination instance",
	edit_rotate_options, edit_rotate_operands, BU_ARG_PARSE_INTERSPERSED,
	NULL, NULL, NULL);

static const struct bu_arg_option edit_scale_options[] = {
    BU_ARG_UNBOUND("k", NULL, "scale-from", BU_ARG_VALUE_RAW, BU_ARG_REQUIRED,
	"FROM", "Set the source scale reference", &edit_reference_shape),
    BU_ARG_UNBOUND("a", NULL, "scale-to", BU_ARG_VALUE_RAW, BU_ARG_REQUIRED,
	"TO", "Set the absolute destination reference", &edit_reference_shape),
    BU_ARG_UNBOUND("r", NULL, "scale-relative", BU_ARG_VALUE_RAW, BU_ARG_REQUIRED,
	"TO", "Set the relative destination or factor", &edit_reference_shape),
    BU_ARG_UNBOUND("c", NULL, "center", BU_ARG_VALUE_RAW, BU_ARG_REQUIRED,
	"CENTER", "Set the scale center", &edit_self_reference_shape),
    BU_ARG_UNBOUND("n", NULL, "natural-origin", BU_ARG_VALUE_FLAG, BU_ARG_NONE, NULL, "Use the natural origin", NULL),
    BU_ARG_OPTION_NULL
};
static const struct bu_arg_operand edit_scale_operands[] = {
    BU_ARG_OPERAND_SHAPED("factor", BU_ARG_VALUE_NUMBER, 0, 3, NULL,
	"One uniform or three per-axis scale factors", NULL,
	&edit_factor_shape),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_schema edit_scale_schema =
    BU_ARG_SCHEMA_EXTERNAL("scale", "Scale a primitive or combination instance",
	edit_scale_options, edit_scale_operands, BU_ARG_PARSE_INTERSPERSED,
	NULL, NULL, NULL);

static const struct bu_arg_schema edit_checkpoint_schema =
    BU_ARG_SCHEMA("checkpoint", "Save a restore point for the current edit session",
	NULL, NULL, BU_ARG_PARSE_STOP_AT_FIRST_OPERAND,
	BU_ARG_SCHEMA_META(NULL, NULL, NULL, NULL));
static const struct bu_arg_schema edit_revert_schema =
    BU_ARG_SCHEMA("revert", "Restore the edit session to its last checkpoint",
	NULL, NULL, BU_ARG_PARSE_STOP_AT_FIRST_OPERAND,
	BU_ARG_SCHEMA_META(NULL, NULL, NULL, NULL));
static const struct bu_arg_schema edit_reset_schema =
    BU_ARG_SCHEMA("reset", "Abandon buffered edits and restore on-disk geometry",
	NULL, NULL, BU_ARG_PARSE_STOP_AT_FIRST_OPERAND,
	BU_ARG_SCHEMA_META(NULL, NULL, NULL, NULL));

static const struct bu_arg_operand edit_mat_operands[] = {
    BU_ARG_OPERAND("element", BU_ARG_VALUE_NUMBER, 16, 16,
	"Row-major 4x4 matrix element", NULL),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_schema edit_mat_schema =
    BU_ARG_SCHEMA("mat", "Apply a row-major 4x4 matrix", NULL,
	edit_mat_operands, BU_ARG_PARSE_STOP_AT_FIRST_OPERAND,
	BU_ARG_SCHEMA_META(NULL, NULL, NULL, NULL));

static const struct bu_arg_operand edit_perturb_operands[] = {
    BU_ARG_OPERAND_VALIDATE("factor", BU_ARG_VALUE_NUMBER, 1, 1,
	bu_arg_nonnegative_number_validate, "Nonnegative perturbation factor", NULL),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_schema edit_perturb_schema =
    BU_ARG_SCHEMA("perturb", "Perturb primitives by a nonnegative factor", NULL,
	edit_perturb_operands, BU_ARG_PARSE_STOP_AT_FIRST_OPERAND,
	BU_ARG_SCHEMA_META(NULL, NULL, NULL, NULL));

static const char * const edit_rotate_aliases[] = {"rot", NULL};
static const char * const edit_scale_aliases[] = {"sca", NULL};
static const struct bu_arg_tree_node edit_generic_nodes[] = {
    BU_ARG_TREE_NODE(&edit_translate_schema, NULL, NULL,
	BU_ARG_TREE_CHILD_AFTER_OPTIONS, NULL),
    BU_ARG_TREE_NODE(&edit_tra_schema, NULL, NULL,
	BU_ARG_TREE_CHILD_AFTER_OPTIONS, NULL),
    BU_ARG_TREE_NODE(&edit_rotate_schema, edit_rotate_aliases, NULL,
	BU_ARG_TREE_CHILD_AFTER_OPTIONS, NULL),
    BU_ARG_TREE_NODE(&edit_scale_schema, edit_scale_aliases, NULL,
	BU_ARG_TREE_CHILD_AFTER_OPTIONS, NULL),
    BU_ARG_TREE_NODE(&edit_checkpoint_schema, NULL, NULL,
	BU_ARG_TREE_CHILD_AFTER_OPTIONS, NULL),
    BU_ARG_TREE_NODE(&edit_revert_schema, NULL, NULL,
	BU_ARG_TREE_CHILD_AFTER_OPTIONS, NULL),
    BU_ARG_TREE_NODE(&edit_reset_schema, NULL, NULL,
	BU_ARG_TREE_CHILD_AFTER_OPTIONS, NULL),
    BU_ARG_TREE_NODE(&edit_mat_schema, NULL, NULL,
	BU_ARG_TREE_CHILD_AFTER_OPTIONS, NULL),
    BU_ARG_TREE_NODE(&edit_perturb_schema, NULL, NULL,
	BU_ARG_TREE_CHILD_AFTER_OPTIONS, NULL),
    BU_ARG_TREE_NODE_NULL
};
static const struct bu_arg_schema edit_generic_root_schema =
    BU_ARG_SCHEMA("edit", "Generic edit operations", NULL, NULL,
	BU_ARG_PARSE_STOP_AT_FIRST_OPERAND,
	BU_ARG_SCHEMA_META(NULL, NULL, NULL, NULL));
static const struct bu_arg_tree edit_generic_tree =
    BU_ARG_TREE(&edit_generic_root_schema, edit_generic_nodes,
	BU_ARG_TREE_CHILD_FIRST);

static int
edit_generic_help_append(struct ged *gedp, const char *operation)
{
    const char *path[2] = {operation, NULL};
    char *help = operation ? bu_arg_tree_help_path(&edit_generic_tree,
	"edit [options] [geometry]", 1, path) :
	bu_arg_tree_help(&edit_generic_tree, "edit [options] [geometry]");
    if (!gedp || !help)
	return BRLCAD_ERROR;
    bu_vls_strcat(gedp->ged_result_str, help);
    bu_free(help, "edit generic help");
    return BRLCAD_OK;
}

/* ------------------------------------------------------------------ *
 * translate
 * ------------------------------------------------------------------ */
class cmd_translate : public ged_subcmd {
    public:
	std::string usage()   override { return std::string("edit [options] [geometry] translate [-a|-r] [-x|-y|-z] [-k FROM] TO"); }
	std::string purpose() override { return std::string("translate primitive or comb instance"); }
	int exec(struct ged *, void *, int, const char **) override;
};
static cmd_translate edit_translate_cmd;

int
cmd_translate::exec(struct ged *gedp, void *u_data, int argc, const char **argv)
{
    if (!gedp || !u_data || !argc || !argv)
	return BRLCAD_ERROR;

    struct ged_edit_ctx *ctx = (struct ged_edit_ctx *)u_data;
    if (ctx->dp == RT_DIR_NULL)
	return BRLCAD_ERROR;

    argc--; argv++;   /* skip "translate" */

    /* ---- Manual option scan ----------------------------------------
     * Supported options:
     *   -a           → absolute mode
     *   -r           → relative mode (default)
     *   -x / -y / -z → per-axis constraint
     *   -n           → natural origin (accepted, ignored)
     *   -k POS|OBJ|. → FROM reference position/object/self-ref
     * Positional args supply the TO destination (coords or object or .)
     * --------------------------------------------------------------- */
    int abs_flag = 0, rel_flag = 0;
    int x_only = 0, y_only = 0, z_only = 0;

    bool   have_k    = false;
    bool   k_is_self = false;   /* -k . → use own keypoint */
    point_t k_pos    = VINIT_ZERO;

    bool   to_is_self = false;  /* positional "." → use own keypoint */
    const char *to_name = NULL; /* positional object name */
    vect_t to_vec = VINIT_ZERO;
    bool   have_to = false;

    int i = 0;
    while (i < argc) {
	if (BU_STR_EQUAL(argv[i], "-a")) { abs_flag = 1; i++; continue; }
	if (BU_STR_EQUAL(argv[i], "-r")) { rel_flag = 1; i++; continue; }
	if (BU_STR_EQUAL(argv[i], "-x")) { x_only   = 1; i++; continue; }
	if (BU_STR_EQUAL(argv[i], "-y")) { y_only   = 1; i++; continue; }
	if (BU_STR_EQUAL(argv[i], "-z")) { z_only   = 1; i++; continue; }
	if (BU_STR_EQUAL(argv[i], "-n")) { i++;           continue; }

	if (BU_STR_EQUAL(argv[i], "-k") && i + 1 < argc) {
	    i++;
	    if (BU_STR_EQUAL(argv[i], ".")) {
		/* "." → use the target object's own keypoint as FROM */
		k_is_self = true;
		i++;
	    } else {
		/* Accept 1–3 floats OR an object name */
		point_t tmp = VINIT_ZERO;
		int nr = _parse_pos_or_obj(&tmp, argv + i, argc - i, gedp);
		if (nr < 1) {
		    bu_vls_printf(gedp->ged_result_str,
			"translate: bad -k argument '%s'\n", argv[i]);
		    return BRLCAD_ERROR;
		}
		VMOVE(k_pos, tmp);
		i += nr;
	    }
	    have_k = true;
	    continue;
	}

	/* Positional: TO destination — also accept negative numbers like "-5" */
	{
	    bool is_neg_num = (argv[i][0] == '-') &&
		(isdigit((unsigned char)argv[i][1]) || argv[i][1] == '.');
	    if ((argv[i][0] != '-' || is_neg_num) && !have_to) {
		if (BU_STR_EQUAL(argv[i], ".")) {
		    /* "." → use the target object's own keypoint as TO */
		    to_is_self = true;
		    have_to    = true;
		    i++;
		} else {
		    int n_coord_flags_l = x_only + y_only + z_only;
		    if (n_coord_flags_l == 0) {
			/* Try 3-vector, then 1-scalar, then object name */
			int vret = bu_arg_vector3_from_argv(to_vec, (size_t)(argc - i),
				(const char * const *)(argv + i));
			if (vret > 0) {
			    have_to = true;
			    i += vret;
			} else {
			    fastf_t f;
			    if (bu_arg_number_from_str(NULL, &f, argv[i])) {
				to_vec[X] = to_vec[Y] = to_vec[Z] = f;
				have_to = true;
				i++;
			    } else {
				to_name = argv[i];
				have_to = true;
				i++;
			    }
			}
		    } else {
			/* Per-axis mode: each axis flag consumes one value or object name */
			if (x_only) {
			if (bu_arg_number_from_str(NULL, &to_vec[X], argv[i])) {
				i++;
			    } else {
				to_name = argv[i];
				i++;
			    }
			}
			if (y_only && i < argc) {
			if (bu_arg_number_from_str(NULL, &to_vec[Y], argv[i])) {
				i++;
			    } else if (!to_name) {
				to_name = argv[i];
				i++;
			    }
			}
			if (z_only && i < argc) {
			if (bu_arg_number_from_str(NULL, &to_vec[Z], argv[i])) {
				i++;
			    } else if (!to_name) {
				to_name = argv[i];
				i++;
			    }
			}
			have_to = true;
		    }
		}
		continue;
	    }
	}

	bu_vls_printf(gedp->ged_result_str,
	    "translate: unexpected argument '%s'\n", argv[i]);
	return BRLCAD_ERROR;
    }

    if (!have_to && !to_is_self && !to_name) {
	bu_vls_printf(gedp->ged_result_str, "translate: missing destination\n");
	return BRLCAD_ERROR;
    }
    if (abs_flag && rel_flag) {
	bu_vls_printf(gedp->ged_result_str,
	    "translate: -a and -r are mutually exclusive\n");
	return BRLCAD_ERROR;
    }

    int  n_coord_flags = x_only + y_only + z_only;
    bool do_abs    = (abs_flag && !rel_flag);

    if (ctx->occurrence) {
	return _edit_occurrence_xform_apply(ctx,
	    [&](const point_t current, mat_t change) -> int
	    {
		point_t from;
		VMOVE(from, k_is_self ? current : k_pos);
		point_t target;
		VMOVE(target, current);
		if (to_name) {
		    point_t destination;
		    if (_edit_get_obj_keypoint(&destination, to_name, gedp) !=
			BRLCAD_OK)
			return BRLCAD_ERROR;
		    if (n_coord_flags) {
			if (x_only) target[X] = destination[X];
			if (y_only) target[Y] = destination[Y];
			if (z_only) target[Z] = destination[Z];
		    } else {
			VMOVE(target, destination);
		    }
		} else if (!to_is_self) {
		    vect_t value;
		    VSCALE(value, to_vec, gedp->dbip->dbi_local2base);
		    if (do_abs) {
			VMOVE(target, value);
			if (n_coord_flags) {
			    if (!x_only) target[X] = current[X];
			    if (!y_only) target[Y] = current[Y];
			    if (!z_only) target[Z] = current[Z];
			}
		    } else if (n_coord_flags) {
			if (x_only) target[X] += value[X];
			if (y_only) target[Y] += value[Y];
			if (z_only) target[Z] += value[Z];
		    } else {
			VADD2(target, current, value);
		    }
		}
		if (have_k && (to_is_self || (to_name && !n_coord_flags) ||
			do_abs)) {
		    vect_t offset;
		    VSUB2(offset, target, from);
		    VADD2(target, current, offset);
		}
		vect_t delta;
		VSUB2(delta, target, current);
		MAT_IDN(change);
		MAT_DELTAS_VEC(change, delta);
		return BRLCAD_OK;
	    });
    }

    return _edit_xform_apply(ctx,
	[&](struct rt_edit *s) -> int
	{
	    vect_t to_vec_base;
	    VSCALE(to_vec_base, to_vec, s->local2base);

	    /* Resolve FROM position (k) */
	    point_t from_kp = VINIT_ZERO;
	    bool     have_from = false;
	    if (k_is_self) {
		VMOVE(from_kp, s->e_keypoint);
		have_from = true;
	    } else if (have_k) {
		VMOVE(from_kp, k_pos);
		have_from = true;
	    }

	    /* Resolve TO position */
	    vect_t target;
	    if (to_is_self) {
		/* "." as TO: use own keypoint — meaningful when -k FROM is given */
		point_t own_kp;
		VMOVE(own_kp, s->e_keypoint);
		if (have_from) {
		    vect_t delta;
		    VSUB2(delta, own_kp, from_kp);
		    VADD2(target, s->e_keypoint, delta);
		} else {
		    /* No -k: translate by zero (no-op, but valid) */
		    VMOVE(target, s->e_keypoint);
		}
	    } else if (to_name) {
		/* TO is an object name */
		point_t to_kp;
		if (_edit_get_obj_keypoint(&to_kp, to_name, gedp) != BRLCAD_OK) {
		    bu_vls_printf(gedp->ged_result_str,
			"translate: cannot resolve object '%s'\n", to_name);
		    return BRLCAD_ERROR;
		}
		if (n_coord_flags > 0) {
		    /* Per-component extraction: use flagged axes from to_kp,
		     * keep other axes at current keypoint (absolute move). */
		    VMOVE(target, s->e_keypoint);
		    if (x_only) target[X] = to_kp[X];
		    if (y_only) target[Y] = to_kp[Y];
		    if (z_only) target[Z] = to_kp[Z];
		} else if (have_from) {
		    /* Move so that FROM keypoint coincides with TO keypoint */
		    vect_t delta;
		    VSUB2(delta, to_kp, from_kp);
		    VADD2(target, s->e_keypoint, delta);
		} else {
		    /* Absolute: move directly to the object's keypoint */
		    VMOVE(target, to_kp);
		}
	    } else if (do_abs) {
		/* Absolute translate: to_vec IS the target position */
		VMOVE(target, to_vec_base);
		/* Keep unspecified axes at the current keypoint */
		if (n_coord_flags > 0) {
		    if (!x_only) target[X] = s->e_keypoint[X];
		    if (!y_only) target[Y] = s->e_keypoint[Y];
		    if (!z_only) target[Z] = s->e_keypoint[Z];
		}
		/* When -k FROM is given alongside explicit coordinates,
		 * treat to_vec as the TO reference and move by (TO - FROM). */
		if (have_from) {
		    vect_t delta;
		    VSUB2(delta, target, from_kp);
		    VADD2(target, s->e_keypoint, delta);
		}
	    } else {
		/* Relative translate (default): to_vec is a delta */
		vect_t delta = VINIT_ZERO;
		if (n_coord_flags > 0) {
		    if (x_only) delta[X] = to_vec_base[X];
		    if (y_only) delta[Y] = to_vec_base[Y];
		    if (z_only) delta[Z] = to_vec_base[Z];
		} else {
		    VMOVE(delta, to_vec_base);
		}
		VADD2(target, s->e_keypoint, delta);
	    }

	    rt_edit_set_translation_target(s, target);
	    rt_edit_set_edflag(s, RT_PARAMS_EDIT_TRANS);
	    rt_edit_process(s);
	    return BRLCAD_OK;
	});
}


/* ------------------------------------------------------------------ *
 * tra (alias: translate -r)
 * ------------------------------------------------------------------ */
class cmd_tra : public ged_subcmd {
    public:
	std::string usage()   override { return std::string("edit [options] [geometry] tra X Y Z"); }
	std::string purpose() override { return std::string("relative translate (alias for translate -r X Y Z)"); }
	int exec(struct ged *, void *, int, const char **) override;
};
static cmd_tra edit_tra_cmd;

int
cmd_tra::exec(struct ged *gedp, void *u_data, int argc, const char **argv)
{
    if (!gedp || !u_data || !argc || !argv)
	return BRLCAD_ERROR;

    struct ged_edit_ctx *ctx = (struct ged_edit_ctx *)u_data;
    if (ctx->dp == RT_DIR_NULL)
	return BRLCAD_ERROR;

    argc--; argv++;   /* skip "tra" */

    vect_t delta = VINIT_ZERO;
	int vret = bu_arg_vector3_from_argv(delta, (size_t)argc,
		(const char * const *)argv);
    if (vret <= 0 || vret != argc) {
	edit_generic_help_append(gedp, "tra");
	return BRLCAD_ERROR;
    }

    if (ctx->occurrence) {
	return _edit_occurrence_xform_apply(ctx,
	    [&](const point_t UNUSED(current), mat_t change) -> int
	    {
		vect_t delta_base;
		VSCALE(delta_base, delta, gedp->dbip->dbi_local2base);
		MAT_IDN(change);
		MAT_DELTAS_VEC(change, delta_base);
		return BRLCAD_OK;
	    });
    }

    return _edit_xform_apply(ctx,
	[&](struct rt_edit *s) -> int
	{
	    vect_t delta_base;
	    point_t target;
	    VSCALE(delta_base, delta, s->local2base);
	    VADD2(target, s->e_keypoint, delta_base);
	    rt_edit_set_translation_target(s, target);
	    rt_edit_set_edflag(s, RT_PARAMS_EDIT_TRANS);
	    rt_edit_process(s);
	    return BRLCAD_OK;
	});
}


/* ------------------------------------------------------------------ *
 * Phase C helper: parse a position (1–3 floats) or object-name keypoint.
 * Returns the number of argv tokens consumed (≥ 1), or -1 on failure.
 * ------------------------------------------------------------------ */
static int
_parse_pos_or_obj(point_t *pos, const char **argv, int argc, struct ged *gedp)
{
    if (argc < 1 || !argv || !argv[0])
	return -1;

    fastf_t f0;
	if (bu_arg_number_from_str(NULL, &f0, argv[0])) {
	/* Numeric — consume 1–3 floats */
	(*pos)[X] = (*pos)[Y] = (*pos)[Z] = f0;
	int n = 1;
	fastf_t f1, f2;
	if (n < argc && bu_arg_number_from_str(NULL, &f1, argv[n])) {
	    (*pos)[Y] = f1;
	    n++;
	    if (n < argc && bu_arg_number_from_str(NULL, &f2, argv[n])) {
		(*pos)[Z] = f2;
		n++;
	    }
	}
	VSCALE(*pos, *pos, gedp->dbip->dbi_local2base);
	return n;
    }

    /* Not numeric — try as an object name */
    if (_edit_get_obj_keypoint(pos, argv[0], gedp) == BRLCAD_OK)
	return 1;
    return -1;
}


/* ------------------------------------------------------------------ *
 * rotate
 * ------------------------------------------------------------------ */
class cmd_rotate : public ged_subcmd {
    public:
	std::string usage()   override { return std::string("edit [options] [geometry] rotate [-R] [-x|-y|-z] [[-k AXIS_FROM] [-a|-r AXIS_TO] [-c CENTER] [-d DEGREES]] X [Y [Z]]"); }
	std::string purpose() override { return std::string("rotate primitive or comb instance (Euler angles, or arbitrary-axis with -k/-a/-r)"); }
	int exec(struct ged *, void *, int, const char **) override;
};
static cmd_rotate edit_rotate_cmd;

int
cmd_rotate::exec(struct ged *gedp, void *u_data, int argc, const char **argv)
{
    if (!gedp || !u_data || !argc || !argv)
	return BRLCAD_ERROR;

    struct ged_edit_ctx *ctx = (struct ged_edit_ctx *)u_data;
    if (ctx->dp == RT_DIR_NULL)
	return BRLCAD_ERROR;

    argc--; argv++;   /* skip "rotate" */

    /* ---- Manual option scan --------------------------------------- *
     * Supported options:                                               *
     *   -R                → angles are radians                        *
     *   -x / -y / -z      → Euler single-axis constrain               *
     *   -o                → override axis constraint (Euler mode)      *
     *   -k POS|OBJ        → axis-from (1st use) or angle-from (2nd)  *
     *   -a POS|OBJ        → axis-to   (1st use) or angle-to  (2nd)   *
     *   -r POS|OBJ        → axis-to relative or angle-to relative     *
     *   -c POS|OBJ|.      → rotation center (.=own keypoint)          *
     *   -O POS|OBJ        → angle origin (angle-from reference)       *
     *   -d DEGREES        → explicit rotation angle (axis mode)       *
     *                                                                  *
     * Two -k/-a pairs are supported in axis mode:                     *
     *   first  -k/-a: defines the rotation axis                       *
     *   second -k/-a: defines ANGLE_FROM / ANGLE_TO for implicit      *
     *                 angle derivation (no -d required when present)  *
     *                                                                  *
     * When axis mode is active and no explicit angle (-d or positional)*
     * is given, the rotation angle is derived automatically by         *
     * projecting the ANGLE_FROM → ANGLE_TO arc onto the plane         *
     * perpendicular to the axis through the rotation center.  When no *
     * explicit angle references are supplied, AXIS_FROM and AXIS_TO   *
     * serve double duty as ANGLE_FROM and ANGLE_TO.                   *
     * ----------------------------------------------------------------*/
    bool rad_flag = false;
    bool x_only = false, y_only = false, z_only = false;

    /* Axis mode state */
    bool have_axis_from [[maybe_unused]] = false, have_axis_to = false;
    bool axis_to_rel    = false;
    point_t axis_from   = VINIT_ZERO;   /* axis start position */
    point_t axis_to     = VINIT_ZERO;   /* axis end   position */

    /* Angle reference state (second -k/-a pair, or falls back to axis pts) */
    bool have_angle_from = false, have_angle_to = false;
    bool angle_to_rel [[maybe_unused]] = false;
    point_t angle_from_pos = VINIT_ZERO;
    point_t angle_to_pos   = VINIT_ZERO;

    /* Center / angle-origin */
    bool have_center = false, have_angle_origin = false;
    bool center_is_self = false;   /* -c . → use own keypoint as pivot */
    point_t center       = VINIT_ZERO;
    point_t angle_origin = VINIT_ZERO;

    /* Explicit angle override (-d) */
    bool have_d_angle = false;
    fastf_t d_angle   = 0.0;

    /* Positional angle values (Euler or single) */
    vect_t angles = VINIT_ZERO;
    int n_angle_vals = 0;

    /* Pending flag: last -k/-a/-r seen waits for a positional arg */
    int pending = 0;   /* 0 = none, 'k' = -k, 'a' = -a, 'r' = -r */

    int i = 0;
    while (i < argc) {
	/* ---- Boolean flags ---------------------------------------- */
	if (BU_STR_EQUAL(argv[i], "-R")) { rad_flag = true; i++; continue; }
	if (BU_STR_EQUAL(argv[i], "-x")) { x_only   = true; i++; continue; }
	if (BU_STR_EQUAL(argv[i], "-y")) { y_only   = true; i++; continue; }
	if (BU_STR_EQUAL(argv[i], "-z")) { z_only   = true; i++; continue; }
	if (BU_STR_EQUAL(argv[i], "-o")) { /* override — noted, ignored */ i++; continue; }
	if (BU_STR_EQUAL(argv[i], "-n")) { i++; continue; }   /* natural-origin modifier */

	/* ---- Two-token options ------------------------------------ */
	if (BU_STR_EQUAL(argv[i], "-d") && i + 1 < argc) {
	    i++;
	    if (!bu_arg_number_from_str(NULL, &d_angle, argv[i])) {
		bu_vls_printf(gedp->ged_result_str,
		    "rotate: bad -d angle '%s'\n", argv[i]);
		return BRLCAD_ERROR;
	    }
	    have_d_angle = true;
	    i++;
	    continue;
	}

	if (BU_STR_EQUAL(argv[i], "-c")) {
	    i++;
	    if (i < argc && BU_STR_EQUAL(argv[i], ".")) {
		/* "." → use the target object's own keypoint as center */
		center_is_self = true;
		i++;
	    } else {
		int nr = _parse_pos_or_obj(&center, argv + i, argc - i, gedp);
		if (nr < 1) {
		    bu_vls_printf(gedp->ged_result_str,
			"rotate: bad -c center argument '%s'\n",
			(i < argc) ? argv[i] : "(missing)");
		    return BRLCAD_ERROR;
		}
		have_center = true;
		i += nr;
	    }
	    continue;
	}

	if (BU_STR_EQUAL(argv[i], "-O")) {
	    i++;
	    int nr = _parse_pos_or_obj(&angle_origin, argv + i, argc - i, gedp);
	    if (nr < 1) {
		bu_vls_printf(gedp->ged_result_str,
		    "rotate: bad -O argument '%s'\n",
		    (i < argc) ? argv[i] : "(missing)");
		return BRLCAD_ERROR;
	    }
	    have_angle_origin = true;
	    i += nr;
	    continue;
	}

	/* ---- Pending-position options ------------------------------ */
	if (BU_STR_EQUAL(argv[i], "-k")) { pending = 'k'; i++; continue; }
	if (BU_STR_EQUAL(argv[i], "-a")) { pending = 'a'; i++; continue; }
	if (BU_STR_EQUAL(argv[i], "-r")) { pending = 'r'; i++; continue; }

	/* ---- Positional / pending argument ------------------------- */
	if (pending) {
	    point_t tmp_pos = VINIT_ZERO;
	    int nr = _parse_pos_or_obj(&tmp_pos, argv + i, argc - i, gedp);
	    if (nr < 1) {
		bu_vls_printf(gedp->ged_result_str,
		    "rotate: bad argument for -%c: '%s'\n",
		    pending, argv[i]);
		return BRLCAD_ERROR;
	    }
	    if (pending == 'k') {
		if (!have_axis_to) {
		    /* First -k: sets axis-from */
		    VMOVE(axis_from, tmp_pos);
		    have_axis_from = true;
		} else {
		    /* Second -k: sets angle-from reference */
		    VMOVE(angle_from_pos, tmp_pos);
		    have_angle_from = true;
		}
	    } else if (pending == 'a') {
		if (!have_axis_to) {
		    /* First -a: sets axis-to (absolute) */
		    VMOVE(axis_to, tmp_pos);
		    have_axis_to  = true;
		    axis_to_rel   = false;
		} else {
		    /* Second -a: sets angle-to reference (absolute) */
		    VMOVE(angle_to_pos, tmp_pos);
		    have_angle_to  = true;
		    angle_to_rel   = false;
		}
	    } else { /* 'r' */
		if (!have_axis_to) {
		    /* First -r: sets axis-to (relative to axis-from) */
		    VMOVE(axis_to, tmp_pos);
		    have_axis_to  = true;
		    axis_to_rel   = true;
		} else {
		    /* Second -r: sets angle-to reference (relative) */
		    VMOVE(angle_to_pos, tmp_pos);
		    have_angle_to  = true;
		    angle_to_rel   = true;
		}
	    }
	    pending = 0;
	    i += nr;
	    continue;
	}

	/* ---- Positional angle values ------------------------------- */
	{
	    vect_t packed = VINIT_ZERO;
	    int vret = bu_arg_vector3_from_argv(packed,
		(size_t)(argc - i), (const char * const *)(argv + i));
	    if (vret > 0) {
		if (n_angle_vals) {
		    bu_vls_printf(gedp->ged_result_str,
			"rotate: too many angle values\n");
		    return BRLCAD_ERROR;
		}
		VMOVE(angles, packed);
		n_angle_vals = 3;
		i += vret;
		continue;
	    }
	    fastf_t angle;
	    if (bu_arg_number_from_str(NULL, &angle, argv[i])) {
		if (n_angle_vals >= 3) {
		    bu_vls_printf(gedp->ged_result_str,
			"rotate: too many angle values\n");
		    return BRLCAD_ERROR;
		}
		angles[n_angle_vals++] = angle;
		i++;
		continue;
	    }
	}
	bu_vls_printf(gedp->ged_result_str,
	    "rotate: unknown option or invalid angle '%s'\n", argv[i]);
	return BRLCAD_ERROR;
    }

    if (pending) {
	bu_vls_printf(gedp->ged_result_str,
	    "rotate: missing argument for -%c\n", pending);
	return BRLCAD_ERROR;
    }

    /* ============================================================ *
     *  Mode dispatch                                                *
     * ============================================================ */

    if (have_axis_to) {
	/* ---- AXIS MODE: rotate around an explicit axis ----------- *
	 * Build the axis direction vector.  The rotation angle is     *
	 * either:                                                      *
	 *   (a) explicit via -d DEGREES or a trailing positional      *
	 *   (b) derived from projecting ANGLE_FROM→ANGLE_TO onto the  *
	 *       plane perpendicular to the axis through the center     *
	 *                                                              *
	 * When no explicit angle reference pair is supplied, AXIS_FROM *
	 * and AXIS_TO double as ANGLE_FROM and ANGLE_TO.              */

	/* Build axis direction */
	vect_t axis_dir;
	if (axis_to_rel) {
	    VADD2(axis_dir, axis_from, axis_to);
	} else {
	    VSUB2(axis_dir, axis_to, axis_from);
	}
	fastf_t axlen = MAGNITUDE(axis_dir);
	if (axlen < SMALL_FASTF) {
	    bu_vls_printf(gedp->ged_result_str,
		"rotate: axis-from and axis-to are the same point; "
		"cannot determine rotation axis\n");
	    return BRLCAD_ERROR;
	}
	VSCALE(axis_dir, axis_dir, 1.0 / axlen);

	/* Determine whether we use an explicit angle or compute it. */
	bool have_explicit_angle = (have_d_angle || n_angle_vals >= 1);
	fastf_t explicit_angle_rad = 0.0;
	if (have_explicit_angle) {
	    fastf_t aval = have_d_angle ? d_angle : angles[X];
	    explicit_angle_rad = rad_flag ? aval : aval * DEG2RAD;
	}

	/* Implicit angle references: default to (axis_from, axis_to)  *
	 * when no explicit angle reference pair was given.             */
	point_t af_ref, at_ref;
	VMOVE(af_ref, have_angle_from ? angle_from_pos : axis_from);
	VMOVE(at_ref, have_angle_to   ? angle_to_pos   : axis_to);

	/* Rotation center: -c CENTER overrides, then -O, then default */
	bool use_custom_center = have_center || center_is_self;
	point_t rot_center = VINIT_ZERO;
	if (have_center)      VMOVE(rot_center, center);
	else if (have_angle_origin) VMOVE(rot_center, angle_origin);
	/* center_is_self: resolved inside lambda from s->e_keypoint */

    if (ctx->occurrence) {
	return _edit_occurrence_xform_apply(ctx,
	    [&](const point_t current, mat_t change) -> int
	    {
		point_t actual_center;
		if (center_is_self || (!use_custom_center && !have_angle_origin))
		    VMOVE(actual_center, current);
		else
		    VMOVE(actual_center, rot_center);
		fastf_t angle_rad = explicit_angle_rad;
		if (!have_explicit_angle) {
		    vect_t from_vector, to_vector;
		    VSUB2(from_vector, af_ref, actual_center);
		    VSUB2(to_vector, at_ref, actual_center);
		    VJOIN1(from_vector, from_vector,
			-VDOT(from_vector, axis_dir), axis_dir);
		    VJOIN1(to_vector, to_vector,
			-VDOT(to_vector, axis_dir), axis_dir);
		    if (MAGNITUDE(from_vector) < SMALL_FASTF ||
			MAGNITUDE(to_vector) < SMALL_FASTF)
			return BRLCAD_ERROR;
		    vect_t cross;
		    VCROSS(cross, from_vector, to_vector);
		    angle_rad = atan2(VDOT(axis_dir, cross),
			VDOT(from_vector, to_vector));
		}
		bn_mat_arb_rot(change, actual_center, axis_dir, angle_rad);
		return BRLCAD_OK;
	    });
    }

	return _edit_xform_apply(ctx,
	    [&](struct rt_edit *s) -> int
	    {
		/* Resolve actual rotation center */
		point_t actual_center;
		if (center_is_self) {
		    VMOVE(actual_center, s->e_keypoint);
		} else if (use_custom_center || have_angle_origin) {
		    VMOVE(actual_center, rot_center);
		} else {
		    VMOVE(actual_center, s->e_keypoint);
		}

		/* Determine the rotation angle in radians */
		fastf_t angle_rad;
		if (have_explicit_angle) {
		    angle_rad = explicit_angle_rad;
		} else {
		    /* Derive angle by projecting af_ref and at_ref onto   *
		     * the plane perpendicular to axis_dir through center. */
		    vect_t vf, vt;
		    VSUB2(vf, af_ref, actual_center);
		    VSUB2(vt, at_ref, actual_center);

		    /* Remove components along the rotation axis */
		    fastf_t df = VDOT(vf, axis_dir);
		    fastf_t dt = VDOT(vt, axis_dir);
		    vect_t vf_proj, vt_proj;
		    VJOIN1(vf_proj, vf, -df, axis_dir);
		    VJOIN1(vt_proj, vt, -dt, axis_dir);

		    fastf_t lf = MAGNITUDE(vf_proj);
		    fastf_t lt = MAGNITUDE(vt_proj);
		    if (lf < SMALL_FASTF || lt < SMALL_FASTF) {
			bu_vls_printf(gedp->ged_result_str,
			    "rotate: angle reference point lies on the "
			    "rotation axis; cannot derive rotation angle\n");
			return BRLCAD_ERROR;
		    }

		    /* Signed angle from vf_proj to vt_proj around axis_dir:
		     *   angle = atan2(dot(axis, cross(vf, vt)), dot(vf, vt)) */
		    vect_t cross_vf_vt;
		    VCROSS(cross_vf_vt, vf_proj, vt_proj);
		    angle_rad = atan2(VDOT(axis_dir, cross_vf_vt),
				     VDOT(vf_proj,  vt_proj));
		}

		/* Build a pure rotation matrix about the world origin,     *
		 * then apply it with the resolved center as the pivot.     */
		mat_t pure_rot;
		MAT_IDN(pure_rot);
		point_t world_origin = VINIT_ZERO;
		bn_mat_arb_rot(pure_rot, world_origin, axis_dir, angle_rad);

		VMOVE(s->e_keypoint, actual_center);
		s->e_keyfixed = 1;
		MAT_IDN(s->acc_rot_sol);
		MAT_COPY(s->incr_change, pure_rot);
		bn_mat_mul2(s->incr_change, s->acc_rot_sol);
		s->e_inpara = 0;
		rt_edit_set_edflag(s, RT_PARAMS_EDIT_ROT);
		rt_edit_process(s);
		return BRLCAD_OK;
	    });
    }

    /* ---- EULER MODE (existing path) ------------------------------ */

    int n_coord_flags = (int)x_only + (int)y_only + (int)z_only;

    if (n_coord_flags == 0) {
	if (n_angle_vals < 1) {
	    /* No positional angles: check for a -d angle */
	    if (have_d_angle) {
		angles[Z] = d_angle;
	    } else {
		bu_vls_printf(gedp->ged_result_str,
		    "rotate: missing angle(s)\n");
		return BRLCAD_ERROR;
	    }
	} else if (n_angle_vals == 1) {
	    /* Single unconstrained angle — 180° is ambiguous */
	    fastf_t adeg = rad_flag ? (angles[X] * RAD2DEG) : angles[X];
	    if (NEAR_EQUAL(fabs(adeg), 180.0, 1e-10)) {
		bu_vls_printf(gedp->ged_result_str,
		    "rotate: single-angle 180° is ambiguous — "
		    "specify axis with -x/-y/-z or use three angles\n");
		return BRLCAD_ERROR;
	    }
	    /* Default single-angle axis: Z */
	    angles[Z] = angles[X];
	    angles[X] = 0.0;
	    angles[Y] = 0.0;
	}
	/* Two or three angles: already in angles[X/Y/Z] */
    } else if (n_coord_flags == 1) {
	/* Single axis flag: the angle is in the positional arg (may *
	 * already be in angles[X] after vector parsing) or -d. */
	fastf_t a = (have_d_angle ? d_angle : (n_angle_vals >= 1 ? angles[X] : 0.0));
	VSETALL(angles, 0.0);
	if (x_only) angles[X] = a;
	else if (y_only) angles[Y] = a;
	else angles[Z] = a;
    } else {
	/* Multiple axis flags: one angle per flag in X/Y/Z order */
	vect_t tmp = VINIT_ZERO;
	int ci = 0;
	if (x_only && ci < n_angle_vals) { tmp[X] = angles[ci++]; }
	if (y_only && ci < n_angle_vals) { tmp[Y] = angles[ci++]; }
	if (z_only && ci < n_angle_vals) { tmp[Z] = angles[ci]; }
	VMOVE(angles, tmp);
    }

    /* Convert radians → degrees if -R was given (librt works in degrees) */
    if (rad_flag) {
	angles[X] *= RAD2DEG;
	angles[Y] *= RAD2DEG;
	angles[Z] *= RAD2DEG;
    }

    bool use_euler_center = have_center || center_is_self;
    point_t euler_center = VINIT_ZERO;
    if (have_center) VMOVE(euler_center, center);
    else if (have_angle_origin) {
	use_euler_center = true;
	VMOVE(euler_center, angle_origin);
    }
    /* center_is_self: resolved inside lambda */

    if (ctx->occurrence) {
	return _edit_occurrence_xform_apply(ctx,
	    [&](const point_t current, mat_t change) -> int
	    {
		point_t center_point;
		if (center_is_self || !use_euler_center)
		    VMOVE(center_point, current);
		else
		    VMOVE(center_point, euler_center);
		mat_t rotation;
		bn_mat_angles(rotation, angles[X], angles[Y], angles[Z]);
		bn_mat_xform_about_pnt(change, rotation, center_point);
		return BRLCAD_OK;
	    });
    }

    return _edit_xform_apply(ctx,
	[&](struct rt_edit *s) -> int
	{
	    if (center_is_self) {
		/* Own keypoint is already in s->e_keypoint; just pin it */
		s->e_keyfixed = 1;
	    } else if (use_euler_center) {
		VMOVE(s->e_keypoint, euler_center);
		s->e_keyfixed = 1;
	    }
	    /* Reset accumulated rotation so the supplied angles are applied
	     * relative to the current geometry state, not accumulated with
	     * any previous interactive rotation */
	    MAT_IDN(s->acc_rot_sol);
	    s->e_para[0] = angles[X];
	    s->e_para[1] = angles[Y];
	    s->e_para[2] = angles[Z];
	    s->e_inpara  = 3;
	    rt_edit_set_edflag(s, RT_PARAMS_EDIT_ROT);
	    rt_edit_process(s);
	    return BRLCAD_OK;
	});
}


/* ------------------------------------------------------------------ *
 * scale
 * ------------------------------------------------------------------ */
class cmd_scale : public ged_subcmd {
    public:
	std::string usage()   override { return std::string("edit [options] [geometry] scale [-k FROM] [-c CENTER] [-a|-r TO] FACTOR"); }
	std::string purpose() override { return std::string("scale primitive or comb instance (uniform or per-axis factor > 0)"); }
	int exec(struct ged *, void *, int, const char **) override;
};
static cmd_scale edit_scale_cmd;

int
cmd_scale::exec(struct ged *gedp, void *u_data, int argc, const char **argv)
{
    if (!gedp || !u_data || !argc || !argv)
	return BRLCAD_ERROR;

    struct ged_edit_ctx *ctx = (struct ged_edit_ctx *)u_data;
    if (ctx->dp == RT_DIR_NULL)
	return BRLCAD_ERROR;

    argc--; argv++;   /* skip "scale" */

    /* Manual scan: -k/-a/-r/-c each take 1–3 number or object-name args. */
    vect_t k_vec = VINIT_ZERO;
    vect_t a_vec = VINIT_ZERO;
    vect_t r_vec = VINIT_ZERO;
    bool have_k = false, have_a = false, have_r = false;

    bool have_center = false;
    bool center_is_self = false;   /* -c . → use own keypoint as pivot */
    point_t center_pos = VINIT_ZERO;

    vect_t pos_vals = VINIT_ZERO;
    int n_pos = 0;

    int i = 0;
    while (i < argc) {
	if (BU_STR_EQUAL(argv[i], "-k") && i + 1 < argc) {
	    i++;
	    point_t tmp = VINIT_ZERO;
	    int nr = _parse_pos_or_obj(&tmp, argv + i, argc - i, gedp);
	    if (nr < 1) {
		bu_vls_printf(gedp->ged_result_str,
		    "scale: bad -k value '%s'\n", argv[i]);
		return BRLCAD_ERROR;
	    }
	    VMOVE(k_vec, tmp);
	    i += nr;
	    have_k = true;
	} else if (BU_STR_EQUAL(argv[i], "-a") && i + 1 < argc) {
	    i++;
	    point_t tmp = VINIT_ZERO;
	    int nr = _parse_pos_or_obj(&tmp, argv + i, argc - i, gedp);
	    if (nr < 1) {
		bu_vls_printf(gedp->ged_result_str,
		    "scale: bad -a value '%s'\n", argv[i]);
		return BRLCAD_ERROR;
	    }
	    VMOVE(a_vec, tmp);
	    i += nr;
	    have_a = true;
	} else if (BU_STR_EQUAL(argv[i], "-r") && i + 1 < argc) {
	    i++;
	    point_t tmp = VINIT_ZERO;
	    int nr = _parse_pos_or_obj(&tmp, argv + i, argc - i, gedp);
	    if (nr > 0) {
		VMOVE(r_vec, tmp);
		i += nr;
	    } else {
		fastf_t f = 0.0;
		if (!bu_arg_number_from_str(NULL, &f, argv[i])) {
		    bu_vls_printf(gedp->ged_result_str,
			"scale: bad -r value '%s'\n", argv[i]);
		    return BRLCAD_ERROR;
		}
		r_vec[X] = r_vec[Y] = r_vec[Z] = f;
		i++;
	    }
	    have_r = true;
	} else if (BU_STR_EQUAL(argv[i], "-c") && i + 1 < argc) {
	    i++;
	    if (BU_STR_EQUAL(argv[i], ".")) {
		/* "." → use the target object's own keypoint as pivot */
		center_is_self = true;
		i++;
	    } else {
		int nr = _parse_pos_or_obj(&center_pos, argv + i, argc - i, gedp);
		if (nr < 1) {
		    bu_vls_printf(gedp->ged_result_str,
			"scale: bad -c center value '%s'\n", argv[i]);
		    return BRLCAD_ERROR;
		}
		have_center = true;
		i += nr;
	    }
	} else if (BU_STR_EQUAL(argv[i], "-n")) {
	    i++;
	} else if (argv[i][0] != '-' ||
		isdigit((unsigned char)argv[i][1]) || argv[i][1] == '.') {
	    /* Positional: the scale factor (1 or 3 numbers) */
	    if (n_pos) {
		bu_vls_printf(gedp->ged_result_str,
		    "scale: too many factor values\n");
		return BRLCAD_ERROR;
	    }
	    int vret = bu_arg_vector3_from_argv(pos_vals, (size_t)(argc - i),
		(const char * const *)(argv + i));
	    if (vret > 0) {
		n_pos = vret;
		i += vret;
	    } else {
		fastf_t f = 0.0;
		if (!bu_arg_number_from_str(NULL, &f, argv[i])) {
		    bu_vls_printf(gedp->ged_result_str,
			"scale: bad factor value '%s'\n", argv[i]);
		    return BRLCAD_ERROR;
		}
		pos_vals[X] = pos_vals[Y] = pos_vals[Z] = f;
		n_pos = 1;
		i++;
	    }
	} else {
	    bu_vls_printf(gedp->ged_result_str,
		"scale: unknown option '%s'\n", argv[i]);
	    return BRLCAD_ERROR;
	}
    }

    /* Scale references define factors, so normalize model coordinates to
     * the database-local numeric values used by this command. */
    if (have_k)
	VSCALE(k_vec, k_vec, gedp->dbip->dbi_base2local);
    if (have_a)
	VSCALE(a_vec, a_vec, gedp->dbip->dbi_base2local);
    if (have_r)
	VSCALE(r_vec, r_vec, gedp->dbip->dbi_base2local);

    /* ---- Determine scale factors from whatever was provided -------- */
    /* Helper: detect if the three vector components are all nearly equal */
    auto vec_is_uniform = [](const vect_t v) -> bool {
	return NEAR_EQUAL(v[X], v[Y], SMALL_FASTF) &&
	       NEAR_EQUAL(v[Y], v[Z], SMALL_FASTF);
    };

    /* Helper: compute a single (uniform) factor from a vector */
    auto vec_to_factor = [](const vect_t v) -> fastf_t {
	if (NEAR_EQUAL(v[X], v[Y], SMALL_FASTF) &&
	    NEAR_EQUAL(v[Y], v[Z], SMALL_FASTF))
	    return v[X];
	return sqrt(VDOT(v, v) / 3.0);
    };

    /* Factor vector (per-axis scale factors before any reference division) */
    vect_t factors = VINIT_ZERO;
    bool have_factors = false;

    if (have_k && have_a && have_r) {
	/* Full ratio model: (-k FROM -a SCALE_TO) defines a SCALE reference
	 * ruler; -r FACTOR is the desired result ruler.
	 * effective_factor[i] = FACTOR[i] / |SCALE_VEC[i]|
	 * This is the two-pair form from the original edit.c design:
	 *   SCALE = SCALE_TO - SCALE_FROM   (the reference "ruler")
	 *   FACTOR = r_vec                  (the desired result "ruler")
	 *   effective = FACTOR / |SCALE|    per axis
	 * Example: -k 5 10 15 -a 7 11 -2 -r 4 2 34
	 *   SCALE = (2, 1, 17) → effective = (4/2, 2/1, 34/17) = (2, 2, 2) */
	vect_t scale_vec;
	VSUB2(scale_vec, a_vec, k_vec);
	for (int j = 0; j < 3; j++) {
	    double sv = fabs(scale_vec[j]);
	    if (sv < SMALL_FASTF) {
		/* SCALE has zero extent on this axis; use FACTOR directly */
		factors[j] = r_vec[j];
	    } else {
		factors[j] = r_vec[j] / sv;
	    }
	}
	have_factors = true;
    } else if (have_r) {
	VMOVE(factors, r_vec);
	have_factors = true;
    } else if (have_k && have_a) {
	/* Factor from the FROM→TO reference vector */
	VSUB2(factors, a_vec, k_vec);
	have_factors = true;
    } else if (n_pos > 0) {
	VMOVE(factors, pos_vals);
	have_factors = true;
    }

    if (!have_factors) {
	edit_generic_help_append(gedp, "scale");
	return BRLCAD_ERROR;
    }

    /* Decide: uniform scale or per-axis scale? */
    bool is_uniform = vec_is_uniform(factors);

    if (ctx->occurrence) {
	if (factors[X] <= 0.0 || factors[Y] <= 0.0 || factors[Z] <= 0.0)
	    return BRLCAD_ERROR;
	return _edit_occurrence_xform_apply(ctx,
	    [&](const point_t current, mat_t change) -> int
	    {
		point_t center;
		VMOVE(center, have_center ? center_pos : current);
		if (is_uniform)
		    return bn_mat_scale_about_pnt(change, center, factors[X]) ?
			BRLCAD_ERROR : BRLCAD_OK;
		mat_t scale = MAT_INIT_IDN;
		scale[0] = factors[X];
		scale[5] = factors[Y];
		scale[10] = factors[Z];
		bn_mat_xform_about_pnt(change, scale, center);
		return BRLCAD_OK;
	    });
    }

    if (is_uniform) {
	/* ---- Uniform scale path ----------------------------------- */
	fastf_t factor = factors[X];
	if (factor <= 0.0) {
	    bu_vls_printf(gedp->ged_result_str,
		"scale: factor must be > 0 (got %g)\n", factor);
	    return BRLCAD_ERROR;
	}

	return _edit_xform_apply(ctx,
	    [&](struct rt_edit *s) -> int
	    {
		if (center_is_self) {
		    /* Own keypoint is already in s->e_keypoint; just pin it */
		    s->e_keyfixed = 1;
		} else if (have_center) {
		    VMOVE(s->e_keypoint, center_pos);
		    s->e_keyfixed = 1;
		}
		/* Set es_scale directly; bypass the e_para/acc_sc_sol
		 * accumulator so that each CLI scale call is relative to
		 * the current geometry state. */
		s->es_scale = factor;
		s->e_inpara  = 0;
		rt_edit_set_edflag(s, RT_PARAMS_EDIT_SCALE);
		rt_edit_process(s);
		return BRLCAD_OK;
	    });
    }

    /* ---- Per-axis (anisotropic) scale path ------------------------ *
     * Build a diagonal scale matrix and apply via ft_mat.             *
     * Note: not all primitive types support anisotropic scale; the    *
     * operation will fail gracefully for those that do not provide     *
     * ft_mat.                                                          */

    /* Validate all three factors */
    if (factors[X] <= 0.0 || factors[Y] <= 0.0 || factors[Z] <= 0.0) {
	bu_vls_printf(gedp->ged_result_str,
	    "scale: all per-axis factors must be > 0 (got %g %g %g)\n",
	    factors[X], factors[Y], factors[Z]);
	return BRLCAD_ERROR;
    }

    /* suppress unused-variable warning for vec_to_factor which is only
     * needed for the uniform branch */
    (void)vec_to_factor;

    return _edit_xform_apply(ctx,
	[&](struct rt_edit *s) -> int
	{
	    struct rt_db_internal *ip = &s->es_int;
	    if (!ip->idb_meth || !ip->idb_meth->ft_mat) {
		bu_vls_printf(gedp->ged_result_str,
		    "scale: this primitive type does not support "
		    "per-axis (anisotropic) scale\n");
		return BRLCAD_ERROR;
	    }

	    /* Resolve the scale center in primitive-local space */
	    point_t c_world = VINIT_ZERO;
	    if (center_is_self) {
		VMOVE(c_world, s->e_keypoint);
	    } else if (have_center) {
		VMOVE(c_world, center_pos);
	    } else {
		/* Use the primitive keypoint */
		VMOVE(c_world, s->e_keypoint);
	    }

	    /* Build a 4×4 per-axis diagonal scale matrix */
	    mat_t diag;
	    MAT_IDN(diag);
	    diag[0]  = factors[X];
	    diag[5]  = factors[Y];
	    diag[10] = factors[Z];

	    /* Wrap it about the center point:
	     *   T(-c) * diag * T(c)                                    */
	    mat_t scale_about_c;
	    bn_mat_xform_about_pnt(scale_about_c, diag, c_world);

	    /* Combine with e_mat / e_invmat like edit_sscale does */
	    mat_t mat1, mat;
	    bn_mat_mul(mat1, scale_about_c, s->e_mat);
	    bn_mat_mul(mat, s->e_invmat, mat1);

	    (*ip->idb_meth->ft_mat)(ip, mat, ip);
	    return BRLCAD_OK;
	});
}


/* ------------------------------------------------------------------ *
 * Shared edit-session helpers
 * ------------------------------------------------------------------ */
static const struct rt_edit_cmd_desc *
_find_desc_cmd(const struct rt_edit_prim_desc *desc, const char *name);


static enum ged_edit_status
_edit_ctx_session(struct ged_edit_ctx *ctx, ged_edit_session_ref *session)
{
    if (session)
	*session = GED_EDIT_SESSION_REF_NULL;
    if (!ctx || !ctx->gedp || !session || ctx->geom_specs.empty() ||
	ctx->geom_specs[0].path.empty())
	return GED_EDIT_INVALID;
    return ged_edit_session_default_get(ctx->gedp,
	ctx->geom_specs[0].path.c_str(), _edit_ctx_target(ctx), 0, session);
}


/* ------------------------------------------------------------------ *
 * checkpoint
 * ------------------------------------------------------------------ */
class cmd_checkpoint : public ged_subcmd {
    public:
	std::string usage()   override { return std::string("edit [options] [geometry] checkpoint"); }
	std::string purpose() override { return std::string("save a restore-point for the current edit session"); }
	int exec(struct ged *, void *, int, const char **) override;
};
static cmd_checkpoint edit_checkpoint_cmd;

int
cmd_checkpoint::exec(struct ged *gedp, void *u_data, int argc, const char **argv)
{
    if (!gedp || !u_data || !argc || !argv)
	return BRLCAD_ERROR;
    if (argc != 1) {
	edit_generic_help_append(gedp, "checkpoint");
	return BRLCAD_ERROR;
    }

    struct ged_edit_ctx *ctx = (struct ged_edit_ctx *)u_data;
    if (ctx->geom_specs.empty() || ctx->geom_specs[0].path.empty())
	return BRLCAD_ERROR;
    ged_edit_session_ref session = GED_EDIT_SESSION_REF_NULL;
    if (ged_edit_session_default_get(gedp,
	    ctx->geom_specs[0].path.c_str(), _edit_ctx_target(ctx), 1,
	    &session) != GED_EDIT_OK)
	return BRLCAD_ERROR;
    return ged_edit_session_checkpoint(gedp, session) == GED_EDIT_OK ?
	BRLCAD_OK : BRLCAD_ERROR;
}


/* ------------------------------------------------------------------ *
 * revert
 * ------------------------------------------------------------------ */
class cmd_revert : public ged_subcmd {
    public:
	std::string usage()   override { return std::string("edit [options] [geometry] revert"); }
	std::string purpose() override { return std::string("restore the edit session to the last checkpoint"); }
	int exec(struct ged *, void *, int, const char **) override;
};
static cmd_revert edit_revert_cmd;

int
cmd_revert::exec(struct ged *gedp, void *u_data, int argc, const char **argv)
{
    if (!gedp || !u_data || !argc || !argv)
	return BRLCAD_ERROR;
    if (argc != 1) {
	edit_generic_help_append(gedp, "revert");
	return BRLCAD_ERROR;
    }

    struct ged_edit_ctx *ctx = (struct ged_edit_ctx *)u_data;
    ged_edit_session_ref session = GED_EDIT_SESSION_REF_NULL;
    if (_edit_ctx_session(ctx, &session) != GED_EDIT_OK) {
	bu_vls_printf(gedp->ged_result_str,
	    "revert: no active edit session for '%s'\n",
	    ctx->geom_specs.empty() ? "" : ctx->geom_specs[0].path.c_str());
	return BRLCAD_ERROR;
    }
    if (ged_edit_session_revert(gedp, session) != GED_EDIT_OK)
	return BRLCAD_ERROR;
    if (!ctx->flag_i && ged_edit_session_commit(gedp, session) != GED_EDIT_OK)
	return BRLCAD_ERROR;
    return BRLCAD_OK;
}


/* ------------------------------------------------------------------ *
 * reset
 * ------------------------------------------------------------------ */
class cmd_reset : public ged_subcmd {
    public:
	std::string usage()   override { return std::string("edit [options] [geometry] reset"); }
	std::string purpose() override { return std::string("abandon in-buffer edit state and revert to on-disk geometry"); }
	int exec(struct ged *, void *, int, const char **) override;
};
static cmd_reset edit_reset_cmd;

int
cmd_reset::exec(struct ged *gedp, void *u_data, int argc, const char **argv)
{
    if (!gedp || !u_data || !argc || !argv)
	return BRLCAD_ERROR;
    if (argc != 1) {
	edit_generic_help_append(gedp, "reset");
	return BRLCAD_ERROR;
    }

    struct ged_edit_ctx *ctx = (struct ged_edit_ctx *)u_data;
    ged_edit_session_ref session = GED_EDIT_SESSION_REF_NULL;
    const enum ged_edit_status found = _edit_ctx_session(ctx, &session);
    if (found == GED_EDIT_NOT_FOUND)
	return BRLCAD_OK;
    if (found != GED_EDIT_OK)
	return BRLCAD_ERROR;
    return ged_edit_session_cancel(gedp, session) == GED_EDIT_OK ?
	BRLCAD_OK : BRLCAD_ERROR;
}


/* ------------------------------------------------------------------ *
 * Shared edit-session inspection and lifecycle
 * ------------------------------------------------------------------ */
class cmd_status : public ged_subcmd {
    public:
	std::string usage()   override { return std::string("edit [geometry] status"); }
	std::string purpose() override { return std::string("report the current shared intermediate edit state"); }
	int exec(struct ged *, void *, int, const char **) override;
};
static cmd_status edit_status_cmd;

int
cmd_status::exec(struct ged *gedp, void *u_data, int argc, const char **argv)
{
    if (!gedp || !u_data || argc != 1 || !argv)
	return BRLCAD_ERROR;

    struct ged_edit_ctx *ctx = (struct ged_edit_ctx *)u_data;
    ged_edit_session_ref session = GED_EDIT_SESSION_REF_NULL;
    if (_edit_ctx_session(ctx, &session) != GED_EDIT_OK) {
	bu_vls_printf(gedp->ged_result_str, "inactive %s\n",
	    ctx->geom_specs.empty() ? "" : ctx->geom_specs[0].path.c_str());
	return BRLCAD_ERROR;
    }

    struct ged_edit_session_info info = {};
    const struct rt_edit_prim_desc *descriptor = NULL;
    struct bu_vls path = BU_VLS_INIT_ZERO;
    if (ged_edit_session_info_get(gedp, session, &info) != GED_EDIT_OK ||
	ged_edit_session_path_get(gedp, session, &path) != GED_EDIT_OK) {
	bu_vls_free(&path);
	return BRLCAD_ERROR;
    }
    (void)ged_edit_session_descriptor_get(gedp, session, &descriptor);
    bu_vls_printf(gedp->ged_result_str,
	"active path=%s type=%s revision=%llu dirty=%d command=%d\n",
	bu_vls_cstr(&path), descriptor && descriptor->prim_type ?
	descriptor->prim_type : "unknown",
	(unsigned long long)info.revision, info.dirty, info.command_id);
    bu_vls_free(&path);
    return BRLCAD_OK;
}


class cmd_get : public ged_subcmd {
    public:
	std::string usage()   override { return std::string("edit [geometry] get operation"); }
	std::string purpose() override { return std::string("read operation values from the shared intermediate state"); }
	int exec(struct ged *, void *, int, const char **) override;
};
static cmd_get edit_get_cmd;

int
cmd_get::exec(struct ged *gedp, void *u_data, int argc, const char **argv)
{
    if (!gedp || !u_data || argc != 2 || !argv || !argv[1])
	return BRLCAD_ERROR;

    struct ged_edit_ctx *ctx = (struct ged_edit_ctx *)u_data;
    ged_edit_session_ref session = GED_EDIT_SESSION_REF_NULL;
    if (_edit_ctx_session(ctx, &session) != GED_EDIT_OK) {
	bu_vls_printf(gedp->ged_result_str,
	    "get: no active edit session for '%s'\n",
	    ctx->geom_specs.empty() ? "" : ctx->geom_specs[0].path.c_str());
	return BRLCAD_ERROR;
    }

    const struct rt_edit_prim_desc *descriptor = NULL;
    if (ged_edit_session_descriptor_get(gedp, session, &descriptor) !=
	GED_EDIT_OK || !descriptor)
	return BRLCAD_ERROR;
    const struct rt_edit_cmd_desc *command = _find_desc_cmd(descriptor, argv[1]);
    if (!command) {
	bu_vls_printf(gedp->ged_result_str,
	    "get: unknown operation '%s' for %s\n", argv[1],
	    descriptor->prim_label ? descriptor->prim_label : "primitive");
	return BRLCAD_ERROR;
    }

    struct rt_edit_cmd_values values = {};
    if (ged_edit_session_command_values_get(gedp, session, command->cmd_id,
	    &values) != GED_EDIT_OK) {
	bu_vls_printf(gedp->ged_result_str,
	    "get: operation '%s' does not provide current-value readback\n",
	    argv[1]);
	return BRLCAD_ERROR;
    }

    bu_vls_printf(gedp->ged_result_str, "%s", argv[1]);
    for (int parameter_index = 0; parameter_index < command->nparam;
	parameter_index++) {
	const struct rt_edit_param_desc *parameter =
	    &command->params[parameter_index];
	if (parameter->type == RT_EDIT_PARAM_STRING) {
	    if (parameter->index >= 0 && parameter->index < RT_EDIT_MAXSTR &&
		values.string_valid[parameter->index]) {
		struct bu_vls encoded = BU_VLS_INIT_ZERO;
		bu_vls_encode(&encoded, values.strings[parameter->index]);
		bu_vls_printf(gedp->ged_result_str, " %s",
		    bu_vls_cstr(&encoded));
		bu_vls_free(&encoded);
	    }
	    continue;
	}

	int width = 1;
	if (parameter->type == RT_EDIT_PARAM_SCALAR_LIST ||
	    parameter->type == RT_EDIT_PARAM_INTEGER_LIST)
	    width = (int)values.value_count - parameter->index;
	else if (parameter->type == RT_EDIT_PARAM_POINT2 ||
	    parameter->type == RT_EDIT_PARAM_VECTOR2)
	    width = 2;
	else if (parameter->type == RT_EDIT_PARAM_POINT ||
	    parameter->type == RT_EDIT_PARAM_VECTOR ||
	    parameter->type == RT_EDIT_PARAM_COLOR)
	    width = 3;
	else if (parameter->type == RT_EDIT_PARAM_MATRIX)
	    width = 16;
	for (int value_offset = 0; value_offset < width; value_offset++) {
	    const int value_index = parameter->index + value_offset;
	    if (value_index >= 0 && value_index < RT_EDIT_MAXPARA &&
		values.value_valid[value_index])
		bu_vls_printf(gedp->ged_result_str, " %.17g",
		    values.values[value_index]);
	}
    }
    bu_vls_putc(gedp->ged_result_str, '\n');
    return BRLCAD_OK;
}


class cmd_commit : public ged_subcmd {
    public:
	std::string usage()   override { return std::string("edit [geometry] commit"); }
	std::string purpose() override { return std::string("commit and close the shared edit session"); }
	int exec(struct ged *, void *, int, const char **) override;
};
static cmd_commit edit_commit_cmd;

int
cmd_commit::exec(struct ged *gedp, void *u_data, int argc, const char **argv)
{
    if (!gedp || !u_data || argc != 1 || !argv)
	return BRLCAD_ERROR;

    struct ged_edit_ctx *ctx = (struct ged_edit_ctx *)u_data;
    ged_edit_session_ref session = GED_EDIT_SESSION_REF_NULL;
    if (_edit_ctx_session(ctx, &session) != GED_EDIT_OK) {
	bu_vls_printf(gedp->ged_result_str,
	    "commit: no active edit session for '%s'\n",
	    ctx->geom_specs.empty() ? "" : ctx->geom_specs[0].path.c_str());
	return BRLCAD_ERROR;
    }
    return ged_edit_session_commit(gedp, session) == GED_EDIT_OK ?
	BRLCAD_OK : BRLCAD_ERROR;
}


class cmd_cancel : public ged_subcmd {
    public:
	std::string usage()   override { return std::string("edit [geometry] cancel"); }
	std::string purpose() override { return std::string("discard and close the shared edit session"); }
	int exec(struct ged *, void *, int, const char **) override;
};
static cmd_cancel edit_cancel_cmd;

int
cmd_cancel::exec(struct ged *gedp, void *u_data, int argc, const char **argv)
{
    if (!gedp || !u_data || argc != 1 || !argv)
	return BRLCAD_ERROR;

    struct ged_edit_ctx *ctx = (struct ged_edit_ctx *)u_data;
    ged_edit_session_ref session = GED_EDIT_SESSION_REF_NULL;
    if (_edit_ctx_session(ctx, &session) != GED_EDIT_OK) {
	bu_vls_printf(gedp->ged_result_str,
	    "cancel: no active edit session for '%s'\n",
	    ctx->geom_specs.empty() ? "" : ctx->geom_specs[0].path.c_str());
	return BRLCAD_ERROR;
    }
    return ged_edit_session_cancel(gedp, session) == GED_EDIT_OK ?
	BRLCAD_OK : BRLCAD_ERROR;
}


/* ------------------------------------------------------------------ *
 * mat  — apply a raw 4×4 matrix to the primitive
 * ------------------------------------------------------------------ */
class cmd_mat : public ged_subcmd {
    public:
	std::string usage()   override { return std::string("edit [options] [geometry] mat M00 M01 ... M33"); }
	std::string purpose() override { return std::string("apply a 4x4 matrix (row-major, 16 values) to the primitive"); }
	int exec(struct ged *, void *, int, const char **) override;
};
static cmd_mat edit_mat_cmd;

int
cmd_mat::exec(struct ged *gedp, void *u_data, int argc, const char **argv)
{
    if (!gedp || !u_data || !argc || !argv)
	return BRLCAD_ERROR;

    struct ged_edit_ctx *ctx = (struct ged_edit_ctx *)u_data;
    if (ctx->dp == RT_DIR_NULL)
	return BRLCAD_ERROR;

    argc--; argv++;   /* skip "mat" */

    if (argc != 16) {
	bu_vls_printf(gedp->ged_result_str,
	    "mat: exactly 16 values are required (4x4 matrix, row-major order)\n");
	edit_generic_help_append(gedp, "mat");
	return BRLCAD_ERROR;
    }

    mat_t mat;
    for (int mi = 0; mi < 16; mi++) {
	if (!bu_arg_number_from_str(NULL, &mat[mi], argv[mi])) {
	    bu_vls_printf(gedp->ged_result_str,
		"mat: bad matrix element [%d]: '%s'\n", mi, argv[mi]);
	    return BRLCAD_ERROR;
	}
    }

    if (ctx->occurrence) {
	return _edit_occurrence_xform_apply(ctx,
	    [&](const point_t UNUSED(current), mat_t change) -> int
	    {
		MAT_COPY(change, mat);
		return BRLCAD_OK;
	    });
    }

    return _edit_xform_apply(ctx,
	[&](struct rt_edit *s) -> int
	{
	    struct rt_db_internal *ip = &s->es_int;
	    if (!ip->idb_meth || !ip->idb_meth->ft_mat) {
		bu_vls_printf(gedp->ged_result_str,
		    "mat: primitive type does not support matrix application\n");
		return BRLCAD_ERROR;
	    }
	    (*ip->idb_meth->ft_mat)(ip, mat, ip);
	    return BRLCAD_OK;
	});
}


// Perturb command
class cmd_perturb : public ged_subcmd {
    public:
	std::string usage()   override { return std::string("edit [options] [geometry] perturb factor"); }
	std::string purpose() override { return std::string("perturb primitive or primitives below comb by the specified factor (must be greater than 0)"); }
	int exec(struct ged *, void *, int, const char **) override;
	struct ged_edit_ctx *ctx;
    private:
	int dp_perturb(struct directory *dp);
	fastf_t factor = 0;
};
static cmd_perturb edit_perturb_cmd;

int
cmd_perturb::dp_perturb(struct directory *dp)
{
    fastf_t lfactor = factor + factor*0.1*bn_rand_half(ctx->prand);
    bu_log("%s: %g\n", dp->d_namep, lfactor);
    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    struct db_i *dbip = ctx->gedp->dbip;
    if (rt_db_get_internal(&intern, dp, dbip, NULL) < 0) {
	bu_log("rt_db_get_internal failed for %s\n", dp->d_namep);
	return BRLCAD_ERROR;
    }

    if (!intern.idb_meth || !intern.idb_meth->ft_perturb) {
	return BRLCAD_ERROR;
    }

    struct rt_db_internal *pintern;
    if (intern.idb_meth->ft_perturb(&pintern, &intern, 1, lfactor) != BRLCAD_OK) {
	bu_log("librt perturbation failed for %s\n", dp->d_namep);
	return BRLCAD_ERROR;
    }
    if (!pintern) {
	bu_log("librt perturbation failed for %s\n", dp->d_namep);
	return BRLCAD_ERROR;
    }

    std::string oname(dp->d_namep);
    db_delete(dbip, dp);
    db_dirdelete(dbip, dp);
    struct directory *ndp = db_diradd(dbip, oname.c_str(), RT_DIR_PHONY_ADDR, 0, RT_DIR_SOLID, (void *)&pintern->idb_type);
    if (ndp == RT_DIR_NULL) {
	bu_log("Cannot add %s to directory\n", oname.c_str());
	rt_db_free_internal(pintern);
	return BRLCAD_ERROR;
    }

    if (rt_db_put_internal(ndp, dbip, pintern) < 0) {
	bu_log("Failed to write %s to database\n", oname.c_str());
	rt_db_free_internal(pintern);
	return BRLCAD_ERROR;
    }

    return BRLCAD_OK;
}

int
cmd_perturb::exec(struct ged *gedp, void *u_data, int argc, const char **argv)
{
    if (!gedp || !u_data || !argc || !argv)
	return BRLCAD_ERROR;

    ctx = (struct ged_edit_ctx *)u_data;
    if (ctx->dp == RT_DIR_NULL)
	return BRLCAD_ERROR;

    argc--; argv++;

    if (argc != 1 || !argv) {
	edit_generic_help_append(gedp, "perturb");
	return BRLCAD_ERROR;
    }

	if (!bu_arg_number_from_str(NULL, &factor, argv[0])) {
	edit_generic_help_append(gedp, "perturb");
	return BRLCAD_ERROR;
    }
    if (factor <= 0.0) {
	if (NEAR_ZERO(factor, SMALL_FASTF))
	    return BRLCAD_OK;
	bu_vls_printf(gedp->ged_result_str,
	    "perturb: factor must be greater than zero\n");
	return BRLCAD_ERROR;
    }

    struct bu_ptbl objs = BU_PTBL_INIT_ZERO;
    if (db_search(&objs, DB_SEARCH_RETURN_UNIQ_DP, "-type shape", 1, &ctx->dp, ctx->gedp->dbip, NULL, NULL, NULL) < 0) {
	bu_vls_printf(gedp->ged_result_str, "search error\n");
	return BRLCAD_ERROR;
    }
    if (!BU_PTBL_LEN(&objs)) {
	bu_vls_printf(gedp->ged_result_str, "no solids\n");
	return BRLCAD_OK;
    }

    int ret = BRLCAD_OK;
    for (size_t i = 0; i < BU_PTBL_LEN(&objs); i++) {
	struct directory *odp = (struct directory *)BU_PTBL_GET(&objs, i);
	int oret = dp_perturb(odp);
	if (oret != BRLCAD_OK)
	    ret = BRLCAD_ERROR;
    }
    bu_ptbl_free(&objs);

    DbiState *dbis = (DbiState *)ctx->gedp->dbi_state;
    if (dbis)
	dbis->update();

    return ret;
}


/* ================================================================== *
 * Phase 3 helpers: descriptor-driven per-primitive editing
 * ================================================================== */

/**
 * Derive a CLI command slug from a descriptor label.
 * Example: "Set Radius 1" → "set_radius_1"
 *          "Set A,B,C"    → "set_a_b_c"
 */
static std::string
_prim_cmd_slug(const char *label)
{
    std::string slug;
    for (const char *p = label; p && *p; p++) {
	if (isalnum((unsigned char)*p))
	    slug += (char)tolower((unsigned char)*p);
	else {
	    if (!slug.empty() && slug.back() != '_')
		slug += '_';
	}
    }
    while (!slug.empty() && slug.back() == '_')
	slug.pop_back();
    return slug;
}


/**
 * Get the DB5 minor type ID for a directory entry by briefly reading the
 * object header.  Returns the minor type ID (>= 0) on success, -1 on failure.
 */
static int
_get_prim_type_for_dp(struct directory *dp, struct db_i *dbip)
{
    if (!dp || !dbip)
	return -1;
    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    if (rt_db_get_internal(&intern, dp, dbip, NULL) < 0)
	return -1;
    int type_id = intern.idb_minor_type;
    rt_db_free_internal(&intern);
    return type_id;
}


/**
 * Find a command descriptor in desc->cmds[] by CLI name.  Tries, in order:
 *   1. Label slug: _prim_cmd_slug(cmd->label)
 *   2. First param name for single-param commands (e.g. "r1" for "Set Radius 1")
 *   3. Label itself (case-insensitive, for forward-compatibility)
 * Returns the matching rt_edit_cmd_desc pointer, or NULL if not found.
 */
static const struct rt_edit_cmd_desc *
_find_desc_cmd(const struct rt_edit_prim_desc *desc, const char *name)
{
    if (!desc || !name)
	return NULL;
    for (int i = 0; i < desc->ncmd; i++) {
	const struct rt_edit_cmd_desc *cmd = &desc->cmds[i];
	struct bu_vls canonical_name = BU_VLS_INIT_ZERO;
	const int name_result = rt_edit_cmd_name(&canonical_name, desc, cmd);
	const bool canonical_match = name_result == BRLCAD_OK &&
	    BU_STR_EQUAL(bu_vls_cstr(&canonical_name), name);
	bu_vls_free(&canonical_name);
	/* 1. Stable canonical name */
	if (canonical_match)
	    return cmd;
	/* 2. Established label-derived command name */
	if (_prim_cmd_slug(cmd->label) == name)
	    return cmd;
	/* 3. First param name (single-param shorthand) */
	if (cmd->nparam == 1 && cmd->params && cmd->params[0].name &&
	    BU_STR_EQUAL(cmd->params[0].name, name))
	    return cmd;
	/* 4. Label itself (case-insensitive) */
	if (bu_strcasecmp(cmd->label, name) == 0)
	    return cmd;
    }
    return NULL;
}


/**
 * Look up a primitive type ID by its prim_type string (e.g. "tor", "ell").
 * Scans EDOBJ[] for a matching ft_edit_desc()->prim_type.
 * Returns the type ID (>= 0) on success, -1 if not found or no descriptor.
 */
static int
_prim_type_id_from_str(const char *type_str)
{
    if (!type_str)
	return -1;
    extern const struct rt_edit_functab EDOBJ[];
    for (int i = 0; EDOBJ[i].magic == RT_FUNCTAB_MAGIC; i++) {
	if (!EDOBJ[i].ft_edit_desc)
	    continue;
	const struct rt_edit_prim_desc *desc = (*EDOBJ[i].ft_edit_desc)();
	if (desc && desc->prim_type && BU_STR_EQUAL(desc->prim_type, type_str))
	    return i;
    }
    return -1;
}


/**
 * Print category-grouped help for a primitive descriptor to ged_result_str.
 */
static void
_print_prim_help(struct ged *gedp, const struct rt_edit_prim_desc *desc, const char *req_type = NULL)
{
    if (!gedp || !desc)
	return;

    bu_vls_printf(gedp->ged_result_str,
	"Per-primitive operations for %s (%s):\n\n",
	desc->prim_label, desc->prim_type);

    /* Collect unique categories in first-appearance order */
    std::vector<std::string> cats;
    std::set<std::string>    seen_cats;
    for (int i = 0; i < desc->ncmd; i++) {
	const char *cat = desc->cmds[i].category ? desc->cmds[i].category : "misc";
	if (seen_cats.find(cat) == seen_cats.end()) {
	    seen_cats.insert(cat);
	    cats.push_back(cat);
	}
    }

    for (const std::string &cat : cats) {
	bu_vls_printf(gedp->ged_result_str, "  [%s]\n", cat.c_str());

	/* Collect cmds in this category; sort by display_order */
	std::vector<const struct rt_edit_cmd_desc *> cmds_in_cat;
	for (int i = 0; i < desc->ncmd; i++) {
	    const char *c = desc->cmds[i].category ? desc->cmds[i].category : "misc";
	    if (cat == c)
		cmds_in_cat.push_back(&desc->cmds[i]);
	}
	std::sort(cmds_in_cat.begin(), cmds_in_cat.end(),
	    [](const struct rt_edit_cmd_desc *a, const struct rt_edit_cmd_desc *b) {
		return a->display_order < b->display_order;
	    });

	for (const struct rt_edit_cmd_desc *cmd : cmds_in_cat) {
	    if (req_type && cmd->req_types) {
		std::string req(cmd->req_types);
		std::string rt(req_type);
		if (req.find(rt) == std::string::npos)
		    continue;
	    }
	    std::string slug = _prim_cmd_slug(cmd->label);
	    bu_vls_printf(gedp->ged_result_str, "    %-24s %s",
		slug.c_str(), cmd->label);
	    if (cmd->nparam > 0) {
		bu_vls_strcat(gedp->ged_result_str, " <");
		for (int pi = 0; pi < cmd->nparam; pi++) {
		    if (pi) bu_vls_strcat(gedp->ged_result_str, "> <");
		    const struct rt_edit_param_desc *p = &cmd->params[pi];
		    bu_vls_strcat(gedp->ged_result_str,
			p->name ? p->name : "value");
		}
		bu_vls_putc(gedp->ged_result_str, '>');
		if (cmd->nparam == 1 && cmd->params[0].units)
		    bu_vls_printf(gedp->ged_result_str, " [%s]",
			cmd->params[0].units);
	    }
	    bu_vls_putc(gedp->ged_result_str, '\n');
	    if (cmd->nparam == 1 && cmd->params && cmd->params[0].name &&
		!BU_STR_EQUAL(cmd->params[0].name, slug.c_str())) {
		bu_vls_printf(gedp->ged_result_str, "    %-24s %s",
		    cmd->params[0].name, "(alias)");
		if (cmd->nparam > 0) {
		    bu_vls_strcat(gedp->ged_result_str, " <");
		    const struct rt_edit_param_desc *p = &cmd->params[0];
		    bu_vls_strcat(gedp->ged_result_str, p->name ? p->name : "value");
		    bu_vls_putc(gedp->ged_result_str, '>');
		    if (p->units)
			bu_vls_printf(gedp->ged_result_str, " [%s]", p->units);
		}
		bu_vls_putc(gedp->ged_result_str, '\n');
	    }
	}
	bu_vls_putc(gedp->ged_result_str, '\n');
    }

}

static int
_print_all_prim_ops(struct ged *gedp, int json_mode)
{
    if (!gedp)
	return BRLCAD_ERROR;

    extern const struct rt_edit_functab EDOBJ[];
    if (json_mode) {
	bu_vls_strcat(gedp->ged_result_str, "[\n");
	bool first_entry = true;
	for (int i = 0; EDOBJ[i].magic == RT_FUNCTAB_MAGIC; i++) {
	    if (!EDOBJ[i].ft_edit_desc)
		continue;
	    if (!first_entry)
		bu_vls_strcat(gedp->ged_result_str, ",\n");
	    struct bu_vls json = BU_VLS_INIT_ZERO;
	    if (rt_edit_type_to_json(&json, i) == BRLCAD_OK)
		bu_vls_printf(gedp->ged_result_str, "%s", bu_vls_cstr(&json));
	    bu_vls_free(&json);
	    first_entry = false;
	}
	bu_vls_strcat(gedp->ged_result_str, "]\n");
	return BRLCAD_OK;
    }

    for (int i = 0; EDOBJ[i].magic == RT_FUNCTAB_MAGIC; i++) {
	if (!EDOBJ[i].ft_edit_desc)
	    continue;
	const struct rt_edit_prim_desc *desc = (*EDOBJ[i].ft_edit_desc)();
	_print_prim_help(gedp, desc);
	bu_vls_putc(gedp->ged_result_str, '\n');
    }

    return BRLCAD_OK;
}


/**
 * Parse CLI arguments into the transient input fields of @a s.
 *
 * argv[0] is the subcommand name (consumed here); parsing begins at argv[1].
 * Returns BRLCAD_OK on success, BRLCAD_ERROR on parse or execution failure.
 */
static int
_parse_desc_cmd_on_edit(struct rt_edit *s, struct ged *gedp,
		       const struct rt_edit_cmd_desc *cmd_desc,
		       int argc, const char **argv)
{
    if (cmd_desc->req_types) {
        const char *type_opt = rt_edit_get_opt(s, "type");
        std::string t;
        if (type_opt) {
            t = type_opt;
        } else {
            struct bn_tol tol = BN_TOL_INIT_TOL;
            if (s->es_int.idb_type == ID_ARB8) {
                int nat = rt_arb_std_type(&s->es_int, &tol);
                switch(nat) {
                    case ARB8: t = "arb8"; break;
                    case ARB7: t = "arb7"; break;
                    case ARB6: t = "arb6"; break;
                    case ARB5: t = "arb5"; break;
                    case ARB4: t = "arb4"; break;
                }
            } else if (s->es_int.idb_type == ID_TGC || s->es_int.idb_type == ID_REC) {
                int nat = rt_tgc_std_type(&s->es_int, &tol);
                switch(nat) {
                    case TGC: t = "tgc"; break;
                    case TRC: t = "trc"; break;
                    case RCC: t = "rcc"; break;
                    case REC: t = "rec"; break;
                    case TEC: t = "tec"; break;
                }
            }
        }
        
        if (!t.empty()) {
            std::string req(cmd_desc->req_types);
            /* simple substring check works because types are distinct (sph, ell, etc.) */
            if (req.find(t) == std::string::npos) {
                if (gedp)
                    bu_vls_printf(gedp->ged_result_str,
                        "edit: command '%s' is not valid for geometry type '%s'\n",
                        cmd_desc->label, t.c_str());
                return BRLCAD_ERROR;
            }
        }
    }

    /* skip the subcommand name */
    argc--; argv++;

    int argi = 0;
    int numeric_count = 0;
    for (int pi = 0; pi < cmd_desc->nparam; pi++) {
	const struct rt_edit_param_desc *p = &cmd_desc->params[pi];

	switch (p->type) {
	    case RT_EDIT_PARAM_SCALAR:
	    case RT_EDIT_PARAM_INTEGER:
	    case RT_EDIT_PARAM_BOOLEAN:
	    case RT_EDIT_PARAM_ENUM:
	    {
		if (argi >= argc) {
		    if (gedp)
			bu_vls_printf(gedp->ged_result_str,
			    "edit: '%s' requires parameter '%s'\n",
			    cmd_desc->label,
			    p->name ? p->name : "value");
		    return BRLCAD_ERROR;
		}
		fastf_t val;
		if (!bu_arg_number_from_str(NULL, &val, argv[argi])) {
		    if (gedp)
			bu_vls_printf(gedp->ged_result_str,
			    "edit: cannot parse '%s' as a number for '%s'\n",
			    argv[argi], p->name ? p->name : "value");
		    return BRLCAD_ERROR;
		}
		s->e_para[p->index] = val;
		numeric_count = std::max(numeric_count, p->index + 1);
		argi++;
		break;
	    }

	    case RT_EDIT_PARAM_POINT2:
	    case RT_EDIT_PARAM_VECTOR2:
	    {
		if (argi + 1 >= argc) {
		    if (gedp)
			bu_vls_printf(gedp->ged_result_str,
			    "edit: '%s' requires U V for parameter '%s'\n",
			    cmd_desc->label,
			    p->name ? p->name : "point");
		    return BRLCAD_ERROR;
		}
		for (int component = 0; component < 2; ++component) {
		    fastf_t value;
		    if (!bu_arg_number_from_str(NULL, &value, argv[argi])) {
			if (gedp)
			    bu_vls_printf(gedp->ged_result_str,
				"edit: cannot parse '%s' as a number\n",
				argv[argi]);
			return BRLCAD_ERROR;
		    }
		    s->e_para[p->index + component] = value;
		    ++argi;
		}
		numeric_count = std::max(numeric_count, p->index + 2);
		break;
	    }

	    case RT_EDIT_PARAM_POINT:
	    case RT_EDIT_PARAM_VECTOR:
	    {
		if (argi + 2 >= argc) {
		    if (gedp)
			bu_vls_printf(gedp->ged_result_str,
			    "edit: '%s' requires X Y Z for parameter '%s'\n",
			    cmd_desc->label,
			    p->name ? p->name : "vector");
		    return BRLCAD_ERROR;
		}
		for (int ci = 0; ci < 3; ci++) {
		    fastf_t val;
		    if (!bu_arg_number_from_str(NULL, &val, argv[argi])) {
			if (gedp)
			    bu_vls_printf(gedp->ged_result_str,
				"edit: cannot parse '%s' as a number\n",
				argv[argi]);
			return BRLCAD_ERROR;
		    }
		    s->e_para[p->index + ci] = val;
		    argi++;
		}
		numeric_count = std::max(numeric_count, p->index + 3);
		break;
	    }

	    case RT_EDIT_PARAM_COLOR:
	    {
		/* RGB triple as three 0-255 values */
		if (argi + 2 >= argc) {
		    if (gedp)
			bu_vls_printf(gedp->ged_result_str,
			    "edit: '%s' requires R G B for parameter '%s'\n",
			    cmd_desc->label,
			    p->name ? p->name : "color");
		    return BRLCAD_ERROR;
		}
		for (int ci = 0; ci < 3; ci++) {
		    fastf_t val;
		    if (!bu_arg_number_from_str(NULL, &val, argv[argi])) {
			if (gedp)
			    bu_vls_printf(gedp->ged_result_str,
				"edit: cannot parse color component '%s'\n",
				argv[argi]);
			return BRLCAD_ERROR;
		    }
		    s->e_para[p->index + ci] = val;
		    argi++;
		}
		numeric_count = std::max(numeric_count, p->index + 3);
		break;
	    }

	    case RT_EDIT_PARAM_MATRIX:
	    {
		/* 16 row-major values */
		if (argi + 15 >= argc) {
		    if (gedp)
			bu_vls_printf(gedp->ged_result_str,
			    "edit: '%s' requires 16 matrix elements\n",
			    cmd_desc->label);
		    return BRLCAD_ERROR;
		}
		for (int ci = 0; ci < 16; ci++) {
		    fastf_t val;
		    if (!bu_arg_number_from_str(NULL, &val, argv[argi])) {
			if (gedp)
			    bu_vls_printf(gedp->ged_result_str,
				"edit: cannot parse matrix element '%s'\n",
				argv[argi]);
			return BRLCAD_ERROR;
		    }
		    s->e_para[p->index + ci] = val;
		    argi++;
		}
		numeric_count = std::max(numeric_count, p->index + 16);
		break;
	    }

	    case RT_EDIT_PARAM_STRING:
	    {
		if (argi >= argc) {
		    if (gedp)
			bu_vls_printf(gedp->ged_result_str,
			    "edit: '%s' requires a string for parameter '%s'\n",
			    cmd_desc->label,
			    p->name ? p->name : "string");
		    return BRLCAD_ERROR;
		}
		rt_edit_set_str(s, p->index, argv[argi]);
		s->e_nstr = p->index + 1;
		argi++;
		break;
	    }

	    case RT_EDIT_PARAM_SCALAR_LIST:
	    case RT_EDIT_PARAM_INTEGER_LIST:
	    {
		const int count = argc - argi;
		const int maximum_count = RT_EDIT_MAXPARA - p->index;
		if (count < p->nenum || count > maximum_count) {
		    if (gedp)
			bu_vls_printf(gedp->ged_result_str,
			    "edit: '%s' requires %d..%d values for '%s'\n",
			    cmd_desc->label, p->nenum, maximum_count,
			    p->name ? p->name : "values");
		    return BRLCAD_ERROR;
		}
		for (int list_index = 0; list_index < count; ++list_index) {
		    fastf_t value;
		    if (!bu_arg_number_from_str(NULL, &value, argv[argi])) {
			if (gedp)
			    bu_vls_printf(gedp->ged_result_str,
				"edit: cannot parse '%s' as a number for '%s'\n",
				argv[argi], p->name ? p->name : "values");
			return BRLCAD_ERROR;
		    }
		    s->e_para[p->index + list_index] = value;
		    ++argi;
		}
		numeric_count = std::max(numeric_count, p->index + count);
		break;
	    }

	    default:
		break;
	}
    }

    if (argi != argc) {
	if (gedp)
	    bu_vls_printf(gedp->ged_result_str,
		"edit: '%s' received %d unexpected argument%s\n",
		cmd_desc->label, argc - argi, argc - argi == 1 ? "" : "s");
	return BRLCAD_ERROR;
    }

    s->e_inpara = numeric_count;
    return BRLCAD_OK;
}


/**
 * Descriptor-driven subcommand dispatch through the shared edit session.
 */
static int
_exec_desc_cmd(struct ged *gedp, struct ged_edit_ctx *ctx,
	       const struct rt_edit_cmd_desc *cmd_desc,
	       int argc, const char **argv)
{
    if (!gedp || !ctx || !cmd_desc || ctx->dp == RT_DIR_NULL ||
	ctx->geom_specs.empty() || ctx->geom_specs[0].path.empty())
	return BRLCAD_ERROR;
    if (ctx->occurrence)
	return BRLCAD_ERROR;

    const char *path = ctx->geom_specs[0].path.c_str();
    ged_edit_session_ref session = GED_EDIT_SESSION_REF_NULL;
    const enum ged_edit_status found = ged_edit_session_default_get(gedp,
	path, GED_EDIT_TARGET_OBJECT, 0, &session);
    const bool created = found == GED_EDIT_NOT_FOUND;
    if (found != GED_EDIT_OK && !created)
	return BRLCAD_ERROR;
    if (created) {
	const enum ged_edit_status begun = ged_edit_session_default_get(gedp,
	    path, GED_EDIT_TARGET_OBJECT, 1, &session);
	if (begun != GED_EDIT_OK) {
	    if (begun == GED_EDIT_CONFLICT)
		bu_vls_printf(gedp->ged_result_str,
		    "edit: another occurrence of this object is already being edited\n");
	    return BRLCAD_ERROR;
	}
    }

    struct db_full_path full_path;
    db_full_path_init(&full_path);
    if (db_string_to_path(&full_path, gedp->dbip, path) < 0) {
	if (created)
	    (void)ged_edit_session_cancel(gedp, session);
	db_free_full_path(&full_path);
	return BRLCAD_ERROR;
    }
    struct rt_edit *state = ged_edit_buf_get(gedp, &full_path);
    db_free_full_path(&full_path);
    if (!state) {
	if (created)
	    (void)ged_edit_session_cancel(gedp, session);
	return BRLCAD_ERROR;
    }
    for (const auto &option : ctx->options)
	(void)rt_edit_set_opt(state, option.first.c_str(), option.second.c_str());

    if (_parse_desc_cmd_on_edit(state, gedp, cmd_desc, argc, argv) !=
	    BRLCAD_OK) {
	state->e_inpara = 0;
	state->e_nstr = 0;
	memset(state->e_str, 0, sizeof(state->e_str));
	if (created)
	    (void)ged_edit_session_cancel(gedp, session);
	return BRLCAD_ERROR;
    }

    fastf_t values[RT_EDIT_MAXPARA] = {};
    char string_values[RT_EDIT_MAXSTR][RT_EDIT_MAXSTR_LEN] = {};
    const char *strings[RT_EDIT_MAXSTR] = {};
    const size_t value_count = (size_t)state->e_inpara;
    const size_t string_count = (size_t)state->e_nstr;
    if (value_count)
	memcpy(values, state->e_para, value_count * sizeof(fastf_t));
    for (size_t i = 0; i < string_count; ++i) {
	bu_strlcpy(string_values[i], state->e_str[i], sizeof(string_values[i]));
	strings[i] = string_values[i];
    }

    struct ged_edit_command_input input = {};
    input.command_id = cmd_desc->cmd_id;
    input.values = values;
    input.value_count = value_count;
    input.strings = strings;
    input.string_count = string_count;
    struct bview cli_view;
    _edit_cli_view_init(&cli_view);
    struct bview *saved_view = state->vp;
    state->vp = &cli_view;
    const enum ged_edit_status applied = ged_edit_session_apply(gedp,
	session, &input);
    state->vp = saved_view;
    if (applied != GED_EDIT_OK) {
	if (created)
	    (void)ged_edit_session_cancel(gedp, session);
	if (!bu_vls_strlen(gedp->ged_result_str))
	    bu_vls_printf(gedp->ged_result_str,
		"edit: command '%s' was rejected (%d)\n",
		cmd_desc->label, (int)applied);
	return BRLCAD_ERROR;
    }

    if (ctx->flag_i)
	return BRLCAD_OK;
    return ged_edit_session_commit(gedp, session) == GED_EDIT_OK ?
	BRLCAD_OK : BRLCAD_ERROR;
}


static int
_parse_edit_list_all(struct bu_vls *msg, const char *arg, void *storage)
{
    int *value = (int *)storage;

    if (!value)
	return arg && !BU_STR_EQUAL(arg, "json") ? -1 : 0;
    if (!arg) {
	*value = 1;
	return 0;
    }
    if (BU_STR_EQUAL(arg, "json")) {
	*value = 2;
	return 0;
    }
    if (msg)
	bu_vls_printf(msg, "invalid format for --list-all-prim-ops: %s (expected json)\n", arg);
    return -1;
}


static const char * const edit_global_ops[] = {
    "rot", "rotate", "tra", "translate", "sca", "scale", "perturb",
    "checkpoint", "revert", "reset", "mat", NULL
};


static const struct bu_arg_option edit_options[] = {
    BU_ARG_FLAG("h", "help", struct ged_edit_ctx, help, "Print help"),
    BU_ARG_FLAG("v", "verbose", struct ged_edit_ctx, verbosity, "Verbose output"),
    BU_ARG_FLAG("S", "selection", struct ged_edit_ctx, flag_S, "Operate on selection (ignore cmd-line specifier)"),
    BU_ARG_FLAG("f", "force", struct ged_edit_ctx, flag_f, "Force: apply op, write to disk, clear conflict"),
    BU_ARG_FLAG("F", "abandon", struct ged_edit_ctx, flag_F, "Abandon: discard intermediate state, use on-disk"),
    BU_ARG_FLAG("i", "intermediate", struct ged_edit_ctx, flag_i, "Intermediate: apply to temp buffer only (no disk write)"),
    BU_ARG_FLAG(NULL, "occurrence", struct ged_edit_ctx, occurrence, "Edit the final combination arc"),
    BU_ARG_ATTACHED_OPTIONAL(NULL, "list-all-prim-ops", "list-all-prim-ops",
	struct ged_edit_ctx, list_all_prim_ops, _parse_edit_list_all, "json",
	"List all available primitive edit operations (use =json for JSON)"),
    BU_ARG_CUSTOM("O", "option", struct ged_edit_ctx, options, _parse_ged_edit_opt, "key=value", "Pass dynamic option to edit session"),
    BU_ARG_OPTION_NULL
};


static const struct bu_arg_operand edit_native_operands[] = {
    BU_ARG_OPERAND("geometry", BU_ARG_VALUE_RAW, 0, 1, "Database object or primitive type", "ged.geometry_or_primitive"),
    BU_ARG_OPERAND("operation", BU_ARG_VALUE_KEYWORD, 0, 1,
	"Generic or primitive-specific edit operation", NULL),
    BU_ARG_OPERAND("arguments", BU_ARG_VALUE_RAW, 0, BU_ARG_COUNT_UNLIMITED, "Operation-specific arguments", NULL),
    BU_ARG_OPERAND_NULL
};


static int
edit_schema_context_validate(const struct bu_arg_schema *schema, size_t argc,
	const char **argv, size_t cursor_arg, void *context,
	struct bu_arg_validate_result *result)
{
    struct ged *gedp = (struct ged *)context;
    int type_id = -1;
    std::set<std::string> matches;
    std::string prefix;

    (void)schema;
    if (!argc || !((argc == 1 && cursor_arg == argc) || cursor_arg == 1))
	return 0;

    type_id = _prim_type_id_from_str(argv[0]);
    if (type_id < 0 && gedp && gedp->dbip) {
	struct directory *dp = db_lookup(gedp->dbip, argv[0], LOOKUP_QUIET);
	type_id = _get_prim_type_for_dp(dp, gedp->dbip);
    }
    extern const struct rt_edit_functab EDOBJ[];
    if (type_id < 0 || !EDOBJ[type_id].ft_edit_desc)
	return 0;

    if (cursor_arg == 1 && argc > 1)
	prefix = argv[1];
    for (size_t i = 0; edit_global_ops[i]; i++) {
	if (prefix.empty() || !bu_strncmp(edit_global_ops[i], prefix.c_str(), prefix.size()))
	    matches.insert(edit_global_ops[i]);
    }
    const struct rt_edit_prim_desc *desc = (*EDOBJ[type_id].ft_edit_desc)();
    for (int i = 0; desc && i < desc->ncmd; i++) {
	std::string slug = _prim_cmd_slug(desc->cmds[i].label);
	if (prefix.empty() || slug.compare(0, prefix.size(), prefix) == 0)
	    matches.insert(slug);
	if (desc->cmds[i].nparam == 1 && desc->cmds[i].params &&
	    desc->cmds[i].params[0].name) {
	    std::string pname(desc->cmds[i].params[0].name);
	    if (prefix.empty() || pname.compare(0, prefix.size(), prefix) == 0)
		matches.insert(pname);
	}
    }

    if (result->completion_candidates)
	bu_argv_free(result->completion_count, (char **)result->completion_candidates);
    result->completion_count = matches.size();
    result->completion_candidates = (const char **)bu_calloc(matches.size() + 1,
	sizeof(char *), "edit operation candidates");
    size_t oi = 0;
    for (const std::string &match : matches)
	result->completion_candidates[oi++] = bu_strdup(match.c_str());
    return 0;
}


static const struct bu_arg_schema edit_option_schema =
    BU_ARG_SCHEMA_BOUND("edit", "Descriptor-driven primitive editing", edit_options,
	edit_native_operands, BU_ARG_PARSE_OPTIONS_FIRST, NULL, NULL, NULL,
	edit_schema_context_validate);


static int
_edit_help(struct ged *gedp, std::map<std::string, ged_subcmd *> &subcmds,
	   const char *cmdname, const char *cmdargs)
{
    if (!gedp || !cmdname)
	return BRLCAD_ERROR;
    (void)cmdargs;

    if (BU_STR_EQUAL(cmdname, "edit") || BU_STR_EQUAL(cmdname, "help")) {
	char *help = bu_arg_schema_help(&edit_option_schema, "edit");
	if (help) {
	    bu_vls_strcat(gedp->ged_result_str, help);
	    bu_free(help, "edit native help");
	}
	edit_generic_help_append(gedp, NULL);
	return BRLCAD_OK;
    }

    std::map<std::string, ged_subcmd *>::iterator subcmd = subcmds.find(std::string(cmdname));
    if (subcmd == subcmds.end())
	return BRLCAD_ERROR;
    return edit_generic_help_append(gedp, cmdname);
}


/* ================================================================== *
 * Main entry point — three-pass parser
 * ================================================================== */

extern "C" int
ged_edit_core(struct ged *gedp, int argc, const char *argv[])
{
    /* ---- Initialise context ---------------------------------------- */
    struct ged_edit_ctx ctx;
    ctx.gedp         = gedp;
    ctx.help          = 0;
    ctx.list_all_prim_ops = 0;
    ctx.verbosity    = 0;
    ctx.prand        = NULL;
    ctx.flag_S       = 0;
    ctx.flag_f       = 0;
    ctx.flag_F       = 0;
    ctx.flag_i       = 0;
    ctx.occurrence   = 0;
    ctx.from_selection = false;
    ctx.has_conflict = false;
    ctx.dp           = RT_DIR_NULL;
    bn_rand_init(ctx.prand, 0);

    bu_vls_trunc(gedp->ged_result_str, 0);

    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_READ_ONLY(gedp, BRLCAD_ERROR);

    /* Skip past the "edit" command name */
    argc--; argv++;

    bool occurrence_requested = false;
    for (int i = 0; i < argc; ++i) {
	if (BU_STR_EQUAL(argv[i], "--occurrence")) {
	    occurrence_requested = true;
	    break;
	}
    }
    if (occurrence_requested &&
	!db_uses_instance_specifiers(gedp->dbip)) {
	bu_vls_printf(gedp->ged_result_str,
	    "edit: --occurrence requires combination instance specifiers; "
	    "set LIBRT_USE_COMB_INSTANCE_SPECIFIERS=1 before opening the "
	    "database\n");
	return BRLCAD_ERROR;
    }

    /* ---- Build subcommand map --------------------------------------- */
    std::map<std::string, ged_subcmd *> edit_cmds;
    edit_cmds["rot"]        = &edit_rotate_cmd;
    edit_cmds["rotate"]     = &edit_rotate_cmd;
    edit_cmds["tra"]        = &edit_tra_cmd;
    edit_cmds["translate"]  = &edit_translate_cmd;
    edit_cmds["sca"]        = &edit_scale_cmd;
    edit_cmds["scale"]      = &edit_scale_cmd;
    edit_cmds["perturb"]    = &edit_perturb_cmd;
    edit_cmds["checkpoint"] = &edit_checkpoint_cmd;
    edit_cmds["revert"]     = &edit_revert_cmd;
    edit_cmds["reset"]      = &edit_reset_cmd;
    edit_cmds["status"]     = &edit_status_cmd;
    edit_cmds["get"]        = &edit_get_cmd;
    edit_cmds["commit"]     = &edit_commit_cmd;
    edit_cmds["cancel"]     = &edit_cancel_cmd;
    edit_cmds["mat"]        = &edit_mat_cmd;

    const char *bargs_help = "[options] <geometry_specifier> subcommand [args]";

    if (!argc) {
	_edit_help(gedp, edit_cmds, "edit", bargs_help);
	return BRLCAD_OK;
    }

    /* Bare primitive type query: show type help even if a DB object has the
     * same name (e.g., object named "tor"). */
    if (argc == 1) {
	int type_id = _prim_type_id_from_str(argv[0]);
	if (type_id >= 0) {
	    extern const struct rt_edit_functab EDOBJ[];
	    if (!EDOBJ[type_id].ft_edit_desc) {
		bu_vls_printf(gedp->ged_result_str,
		    "edit: no descriptor available for primitive type '%s'\n", argv[0]);
		return BRLCAD_ERROR;
	    }
	    const struct rt_edit_prim_desc *desc = (*EDOBJ[type_id].ft_edit_desc)();
	    _print_prim_help(gedp, desc);
	    return BRLCAD_OK;
	}
    }

    /* Type-help/list queries take precedence over object-name resolution,
     * so names like "tor" in a database don't shadow primitive-type queries. */
    if (argc >= 2) {
	bool type_query = BU_STR_EQUAL(argv[1], "--list-ops") ||
	    BU_STR_EQUAL(argv[1], "--list-ops=json") ||
	    BU_STR_EQUAL(argv[1], "-h") ||
	    BU_STR_EQUAL(argv[1], "--help") ||
	    BU_STR_EQUAL(argv[1], "?");
	if (type_query) {
	    int type_id = _prim_type_id_from_str(argv[0]);
	    if (type_id >= 0) {
		extern const struct rt_edit_functab EDOBJ[];
		if (!EDOBJ[type_id].ft_edit_desc) {
		    bu_vls_printf(gedp->ged_result_str,
			"edit: no descriptor available for primitive type '%s'\n", argv[0]);
		    return BRLCAD_ERROR;
		}
		const struct rt_edit_prim_desc *desc = (*EDOBJ[type_id].ft_edit_desc)();
		if (BU_STR_EQUAL(argv[1], "--list-ops=json")) {
		    struct bu_vls json = BU_VLS_INIT_ZERO;
		    if (rt_edit_type_to_json(&json, type_id) == BRLCAD_OK) {
			bu_vls_printf(gedp->ged_result_str, "%s", bu_vls_cstr(&json));
			bu_vls_free(&json);
			return BRLCAD_OK;
		    }
		    bu_vls_free(&json);
		    bu_vls_printf(gedp->ged_result_str,
			"edit: no JSON descriptor for type '%s'\n", argv[0]);
		    return BRLCAD_ERROR;
		}
		_print_prim_help(gedp, desc);
		return BRLCAD_OK;
	    }
	}
    }

    /* Note whether the first token looks like an option.  If so we
     * can't reliably distinguish option errors from bad geometry specs. */
    bool maybe_opts = (argv[0][0] == '-');

    /* ---- Pass 1: find positions of first geometry spec and subcommand
     *              so we know how many leading tokens are global options. */
    int geom_pos = INT_MAX;
    int cmd_pos  = INT_MAX;

    for (int i = 0; i < argc; i++) {
	/* Check if this token matches a known subcommand name */
	if (edit_cmds.find(std::string(argv[i])) != edit_cmds.end()) {
	    if (cmd_pos == INT_MAX)
		cmd_pos = i;
	    break;
	}

	/* Try to resolve as a geometry specifier */
	ged_edit_geom_spec spec;
	if (_resolve_geom_spec(spec, argv[i], gedp)) {
	    if (geom_pos == INT_MAX) {
		geom_pos = i;
	    }
	    break;
	}
    }

    /* With no geometry or command found yet — all remaining tokens are
     * candidates for options.  Parse them all: if -h is among them, print
     * help and return OK; otherwise report the first token as invalid.
     *
     * Phase 3 intercepts:
     *   edit <type>              → human-readable per-type help
     *   edit <type> --list-ops   → human-readable per-type help (same as above)
     *   edit <type> --list-ops=json → full JSON descriptor
     *   edit --list-all-prim-ops      → human-readable listing for all types
     *   edit --list-all-prim-ops=json → JSON array for all types
     */
    if (geom_pos == INT_MAX && cmd_pos == INT_MAX) {
	if (!maybe_opts && argc >= 1) {
	    int type_id = _prim_type_id_from_str(argv[0]);
	    if (type_id >= 0) {
		extern const struct rt_edit_functab EDOBJ[];
		if (!EDOBJ[type_id].ft_edit_desc) {
		    bu_vls_printf(gedp->ged_result_str,
			"edit: no descriptor available for primitive type '%s'\n", argv[0]);
		    return BRLCAD_ERROR;
		}
		const struct rt_edit_prim_desc *desc =
		    (*EDOBJ[type_id].ft_edit_desc)();

		/* Determine whether a --list-ops[=json] flag was given */
		bool list_ops      = false;
		bool list_ops_json = false;
		if (argc >= 2) {
		    if (BU_STR_EQUAL(argv[1], "--list-ops"))
			list_ops = true;
		    else if (BU_STR_EQUAL(argv[1], "--list-ops=json"))
			list_ops = list_ops_json = true;
		    else if (BU_STR_EQUAL(argv[1], "-h") || BU_STR_EQUAL(argv[1], "--help") || BU_STR_EQUAL(argv[1], "?"))
			list_ops = true;
		}

		if (list_ops && list_ops_json) {
		    /* --list-ops=json → emit full JSON descriptor */
		    struct bu_vls json = BU_VLS_INIT_ZERO;
		    if (rt_edit_type_to_json(&json, type_id) == BRLCAD_OK) {
			bu_vls_printf(gedp->ged_result_str,
			    "%s", bu_vls_cstr(&json));
			bu_vls_free(&json);
			return BRLCAD_OK;
		    }
		    bu_vls_free(&json);
		    bu_vls_printf(gedp->ged_result_str,
			"edit: no JSON descriptor for type '%s'\n", argv[0]);
		    return BRLCAD_ERROR;
		}

		/* --list-ops (human-readable) or bare type name → same output */
		_print_prim_help(gedp, desc);
		return BRLCAD_OK;
	    }
	}
	if (maybe_opts) {
	    struct bu_vls opterrs = BU_VLS_INIT_ZERO;
	    int opt_ret = bu_arg_schema_parse(&edit_option_schema, &ctx, &opterrs,
		argc, argv);
	    if (opt_ret < 0) {
		bu_vls_printf(gedp->ged_result_str, "%s", bu_vls_cstr(&opterrs));
		_edit_help(gedp, edit_cmds, "edit", bargs_help);
		bu_vls_free(&opterrs);
		return BRLCAD_ERROR;
	    }
	    bu_vls_free(&opterrs);
	    if (ctx.help) {
		_edit_help(gedp, edit_cmds, "edit", bargs_help);
		return BRLCAD_OK;
	    }
	    if (ctx.list_all_prim_ops) {
		return _print_all_prim_ops(gedp, ctx.list_all_prim_ops == 2 ? 1 : 0);
	    }
	    _edit_help(gedp, edit_cmds, "edit", bargs_help);
	} else {
	    bu_vls_printf(gedp->ged_result_str,
		"Invalid geometry specifier: %s\n", argv[0]);
	}
	return BRLCAD_ERROR;
    }

    /* The option prefix is everything before the first geom or cmd token */
    int opt_prefix_len = (geom_pos < cmd_pos) ? geom_pos : cmd_pos;

    /* Parse global options from the prefix */
    if (opt_prefix_len > 0) {
	struct bu_vls opterrs = BU_VLS_INIT_ZERO;
	int opt_ret = bu_arg_schema_parse(&edit_option_schema, &ctx, &opterrs,
	    opt_prefix_len, argv);
	if (opt_ret < 0) {
	    bu_vls_printf(gedp->ged_result_str, "%s", bu_vls_cstr(&opterrs));
	    _edit_help(gedp, edit_cmds, "edit", bargs_help);
	    bu_vls_free(&opterrs);
	    return BRLCAD_ERROR;
	}
	bu_vls_free(&opterrs);

	/* Shift remaining tokens to front */
	int remaining = argc - opt_prefix_len;
	for (int i = 0; i < remaining; i++)
	    argv[i] = argv[opt_prefix_len + i];
	argc -= opt_prefix_len;

	/* Adjust positions after shift */
	if (geom_pos != INT_MAX) geom_pos -= opt_prefix_len;
	if (cmd_pos  != INT_MAX) cmd_pos  -= opt_prefix_len;
    }

    /* Handle -h after option processing */
    if (ctx.help) {
	const char *cmd_name_for_help = (cmd_pos != INT_MAX) ? argv[cmd_pos] : "edit";
	_edit_help(gedp, edit_cmds, cmd_name_for_help, bargs_help);
	return BRLCAD_OK;
    }

    if (ctx.list_all_prim_ops) {
	return _print_all_prim_ops(gedp, ctx.list_all_prim_ops == 2 ? 1 : 0);
    }

    /* Sanity: geometry must come before command if both present */
    if (geom_pos != INT_MAX && cmd_pos != INT_MAX &&
	    (geom_pos > cmd_pos || cmd_pos != geom_pos + 1)) {
	_edit_help(gedp, edit_cmds, "edit", bargs_help);
	return BRLCAD_ERROR;
    }

    /* ---- Pass 2: collect geometry specifiers ----------------------- */

    /* Re-resolve the geometry specifier(s) into ged_edit_geom_spec entries.
     * The current implementation collects a single specifier (the one at
     * geom_pos).  Multi-object editing (dot batch, multiple paths) is
     * supported structurally but dispatched one-at-a-time. */
    const char *geom_str = NULL;
    if (geom_pos != INT_MAX) {
	geom_str = argv[geom_pos];
	ged_edit_geom_spec spec;
	if (_resolve_geom_spec(spec, geom_str, gedp)) {
	    ctx.geom_specs.push_back(spec);
	}
    }

    /* Selection fallback: if no explicit specifier was given, use the
     * active "default" selection state. */
    if (ctx.geom_specs.empty() && !ctx.flag_F) {
	std::vector<std::string> sel_paths = _edit_selected_paths(gedp);
	for (const std::string &spath : sel_paths) {
	    ged_edit_geom_spec spec;
	    if (_resolve_geom_spec(spec, spath.c_str(), gedp))
		ctx.geom_specs.push_back(spec);
	}
	if (!ctx.geom_specs.empty())
	    ctx.from_selection = true;
    }

    /* Selection conflict arbiter: explicit specifier present AND the same
     * object is also in the active selection → require an arbiter flag. */
    if (!ctx.geom_specs.empty() && !ctx.from_selection && !ctx.flag_S &&
	    !ctx.flag_f && !ctx.flag_F && !ctx.flag_i) {
	std::vector<std::string> sel_paths = _edit_selected_paths(gedp);
	for (const auto &gspec : ctx.geom_specs) {
	    for (const std::string &spath : sel_paths) {
		if (gspec.path == spath) {
		    ctx.has_conflict = true;
		    bu_vls_printf(gedp->ged_result_str,
			"Conflict: \"%s\" has both an explicit command-line "
			"specifier and an active selection.\n"
			"Use -S to operate on the selection, -f to force "
			"a disk write, -F to abandon the intermediate "
			"state, or -i to edit the temp buffer.\n",
			gspec.path.c_str());
		    return BRLCAD_ERROR;
		}
	    }
	}
    }

    /* If -S flag is set, discard explicit specifiers and use selection */
    if (ctx.flag_S) {
	ctx.geom_specs.clear();
	std::vector<std::string> sel_paths = _edit_selected_paths(gedp);
	for (const std::string &spath : sel_paths) {
	    ged_edit_geom_spec spec;
	    if (_resolve_geom_spec(spec, spath.c_str(), gedp))
		ctx.geom_specs.push_back(spec);
	}
	ctx.from_selection = true;
    }

    /* Set convenience dp from first resolved specifier */
    if (!ctx.geom_specs.empty()) {
	ctx.dp = ctx.geom_specs[0].dp;
    }

    /* -F deliberately abandons only command-selected state.  Public clients
     * may own independent variants for the same path and must retain control
     * of their session lifetimes. */
    if (ctx.flag_F) {
	for (const auto &spec : ctx.geom_specs) {
	    ged_edit_session_ref session = GED_EDIT_SESSION_REF_NULL;
	    const enum ged_edit_status found = ged_edit_session_default_get(gedp,
		spec.path.c_str(), _edit_ctx_target(&ctx), 0, &session);
	    if (found == GED_EDIT_NOT_FOUND)
		continue;
	    if (found != GED_EDIT_OK ||
		ged_edit_session_cancel(gedp, session) != GED_EDIT_OK) {
		bu_vls_printf(gedp->ged_result_str,
		    "edit: unable to abandon intermediate state for '%s'\n",
		    spec.path.c_str());
		return BRLCAD_ERROR;
	    }
	}
    }

    /* Advance past the geometry token */
    if (geom_str) {
	argc--; argv++;
    }

    /* ---- Pass 3: subcommand dispatch ------------------------------- */

    if (!argc || !argv[0]) {
	if (!ctx.geom_specs.empty() || ctx.from_selection) {
	    /* Object specified but no subcommand */
	    bu_vls_printf(gedp->ged_result_str,
		"No subcommand specified for \"%s\"\n",
		geom_str ? geom_str : "(selection)");
	} else {
	    _edit_help(gedp, edit_cmds, "edit", bargs_help);
	}
	return BRLCAD_ERROR;
    }

    std::string res_t;
    for (const auto &opt : ctx.options) {
        if (opt.first == "type") {
            res_t = opt.second;
            break;
        }
    }
    if (res_t.empty() && ctx.dp) {
        struct rt_db_internal in;
        if (rt_db_get_internal(&in, ctx.dp, gedp->dbip, (matp_t)NULL) >= 0) {
            struct bn_tol tol = BN_TOL_INIT_TOL;
            if (in.idb_type == ID_ARB8) {
                int nat = rt_arb_std_type(&in, &tol);
                switch(nat) {
                    case ARB8: res_t = "arb8"; break;
                    case ARB7: res_t = "arb7"; break;
                    case ARB6: res_t = "arb6"; break;
                    case ARB5: res_t = "arb5"; break;
                    case ARB4: res_t = "arb4"; break;
                }
            } else if (in.idb_type == ID_TGC || in.idb_type == ID_REC) {
                int nat = rt_tgc_std_type(&in, &tol);
                switch(nat) {
                    case TGC: res_t = "tgc"; break;
                    case TRC: res_t = "trc"; break;
                    case RCC: res_t = "rcc"; break;
                    case REC: res_t = "rec"; break;
                    case TEC: res_t = "tec"; break;
                }
            }
            rt_db_free_internal(&in);
        }
    }
    const char *resolved_type = res_t.empty() ? NULL : res_t.c_str();

    std::string cmd_str(argv[0]);
    if (ctx.occurrence) {
	static const std::set<std::string> occurrence_commands = {
	    "cancel", "checkpoint", "commit", "mat", "reset", "revert",
	    "rot", "rotate", "sca", "scale", "status", "tra", "translate"
	};
	if (!occurrence_commands.count(cmd_str)) {
	    bu_vls_printf(gedp->ged_result_str,
		"edit: '%s' is not available in occurrence mode\n",
		cmd_str.c_str());
	    return BRLCAD_ERROR;
	}
    }
    auto e_it = edit_cmds.find(cmd_str);
    if (e_it == edit_cmds.end()) {
	if (ctx.dp != RT_DIR_NULL &&
	    (BU_STR_EQUAL(argv[0], "-h") || BU_STR_EQUAL(argv[0], "--help") || BU_STR_EQUAL(argv[0], "?"))) {
	    extern const struct rt_edit_functab EDOBJ[];
	    int type_id = _get_prim_type_for_dp(ctx.dp, gedp->dbip);
	    if (type_id >= 0 && EDOBJ[type_id].ft_edit_desc) {
		const struct rt_edit_prim_desc *desc = (*EDOBJ[type_id].ft_edit_desc)();
		_print_prim_help(gedp, desc, resolved_type);
		return BRLCAD_OK;
	    }
	    bu_vls_printf(gedp->ged_result_str,
		"No descriptor help available for this primitive type.\n");
	    return BRLCAD_ERROR;
	}

	/* Phase 3: try descriptor-driven dispatch when the generic map
	 * doesn't know the subcommand.  Look up the primitive type of the
	 * target object and search its ft_edit_desc() descriptor. */
	if (ctx.dp != RT_DIR_NULL) {
	    extern const struct rt_edit_functab EDOBJ[];
	    int type_id = _get_prim_type_for_dp(ctx.dp, gedp->dbip);
	    if (type_id >= 0 && EDOBJ[type_id].ft_edit_desc) {
		const struct rt_edit_prim_desc *desc =
		    (*EDOBJ[type_id].ft_edit_desc)();
		const struct rt_edit_cmd_desc *cmd_desc =
		    _find_desc_cmd(desc, cmd_str.c_str());
		if (cmd_desc)
		    return _exec_desc_cmd(gedp, &ctx, cmd_desc, argc, argv);

		/* Descriptor found but op not in it — print type help */
		bu_vls_printf(gedp->ged_result_str,
		    "Unknown operation '%s' for %s.\n",
		    argv[0], desc->prim_label);
		_print_prim_help(gedp, desc, resolved_type);
		return BRLCAD_ERROR;
	    }
	}
	bu_vls_printf(gedp->ged_result_str,
	    "Unknown subcommand: %s\n", argv[0]);
	_edit_help(gedp, edit_cmds, "edit", bargs_help);
	return BRLCAD_ERROR;
    }

    /* Must have a geometry specifier before dispatching */
    if (ctx.geom_specs.empty()) {
	bu_vls_printf(gedp->ged_result_str,
	    "No valid geometry specifier found; nothing to edit.\n");
	_edit_help(gedp, edit_cmds, "edit", bargs_help);
	return BRLCAD_ERROR;
    }

    return e_it->second->exec(gedp, &ctx, argc, argv);
}



/* ------------------------------------------------------------------ *
 * Plugin entry point and command registration
 * (moved here from edit.c as part of Phase E retirement)
 * ------------------------------------------------------------------ */

#include "../include/plugin.h"
#include "./ged_edit.h"

static int
edit_grammar_validate(struct ged *gedp, const char *input, size_t cursor_pos,
	struct ged_cmd_validate_result *result)
{
    return ged_cmd_native_validate(gedp, &edit_option_schema, input,
	cursor_pos, result);
}


static int
edit_grammar_analyze(struct ged *gedp, const char *input,
	struct ged_cmd_analysis *analysis)
{
    return ged_cmd_native_analyze(gedp, &edit_option_schema, input, analysis);
}


static char *
edit_grammar_json(void)
{
    char *root = bu_arg_schema_describe_json(&edit_option_schema);
    char *operations = bu_arg_tree_describe_json(&edit_generic_tree);
    struct bu_vls json = BU_VLS_INIT_ZERO;

    if (!root || !operations) {
	if (root)
	    bu_free(root, "edit root schema JSON");
	if (operations)
	    bu_free(operations, "edit operation schema JSON");
	return NULL;
    }
    bu_vls_printf(&json, "{\"schema_version\":%d,\"kind\":\"edit\",\"root\":%s,"
	"\"generic_operations\":%s}", BU_ARG_SCHEMA_JSON_VERSION, root,
	operations);
    bu_free(root, "edit root schema JSON");
    bu_free(operations, "edit operation schema JSON");
    return bu_vls_strgrab(&json);
}


static int
edit_grammar_lint(struct bu_vls *msgs)
{
    return bu_arg_schema_lint(&edit_option_schema, msgs) +
	bu_arg_tree_lint(&edit_generic_tree, msgs);
}


static char *
edit_grammar_help(const char *invocation)
{
    char *root = bu_arg_schema_help(&edit_option_schema, invocation);
    char *operations = bu_arg_tree_help(&edit_generic_tree,
	"edit [options] [geometry]");
    struct bu_vls help = BU_VLS_INIT_ZERO;

    if (root) {
	bu_vls_strcat(&help, root);
	bu_free(root, "edit root schema help");
    }
    if (operations) {
	bu_vls_strcat(&help, operations);
	bu_free(operations, "edit operation schema help");
    }
    return bu_vls_strgrab(&help);
}


static const struct ged_cmd_grammar edit_grammar = {
    "edit", "Descriptor-driven primitive editing", edit_grammar_validate,
    edit_grammar_analyze, edit_grammar_json, edit_grammar_lint, NULL,
    edit_grammar_help
};

static const struct bu_arg_operand edarb_args[] = {
    BU_ARG_OPERAND("arguments", BU_ARG_VALUE_RAW, 1, BU_ARG_COUNT_UNLIMITED,
	"ARB and operation-specific arguments", NULL),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_schema edarb_root_schema = {
    "edarb", "Apply legacy ARB edit operations", NULL, NULL,
    BU_ARG_PARSE_STOP_AT_FIRST_OPERAND, BU_ARG_SCHEMA_CONSTRAINTS(NULL, NULL)
};
static const struct bu_arg_schema edarb_edgedir_schema = {
    "edgedir", "Set an ARB edge direction", NULL, edarb_args,
    BU_ARG_PARSE_STOP_AT_FIRST_OPERAND, BU_ARG_SCHEMA_CONSTRAINTS(NULL, NULL)
};
static const struct bu_arg_schema edarb_extrude_schema = {
    "extrude", "Extrude an ARB face", NULL, edarb_args,
    BU_ARG_PARSE_STOP_AT_FIRST_OPERAND, BU_ARG_SCHEMA_CONSTRAINTS(NULL, NULL)
};
static const struct bu_arg_schema edarb_mirror_schema = {
    "mirror", "Mirror an ARB", NULL, edarb_args,
    BU_ARG_PARSE_STOP_AT_FIRST_OPERAND, BU_ARG_SCHEMA_CONSTRAINTS(NULL, NULL)
};
static const struct bu_arg_schema edarb_permute_schema = {
    "permute", "Permute ARB vertices", NULL, edarb_args,
    BU_ARG_PARSE_STOP_AT_FIRST_OPERAND, BU_ARG_SCHEMA_CONSTRAINTS(NULL, NULL)
};
static const struct bu_arg_tree_node edarb_subcommands[] = {
    BU_ARG_TREE_NODE(&edarb_edgedir_schema, NULL, NULL, BU_ARG_TREE_CHILD_AFTER_OPTIONS, NULL),
    BU_ARG_TREE_NODE(&edarb_extrude_schema, NULL, NULL, BU_ARG_TREE_CHILD_AFTER_OPTIONS, NULL),
    BU_ARG_TREE_NODE(&edarb_mirror_schema, NULL, NULL, BU_ARG_TREE_CHILD_AFTER_OPTIONS, NULL),
    BU_ARG_TREE_NODE(&edarb_permute_schema, NULL, NULL, BU_ARG_TREE_CHILD_AFTER_OPTIONS, NULL),
    BU_ARG_TREE_NODE_NULL
};
static const struct bu_arg_tree edarb_tree = {
    &edarb_root_schema, edarb_subcommands, BU_ARG_TREE_CHILD_FIRST
};
static int
edarb_grammar_validate(struct ged *gedp, const char *input, size_t cursor_pos,
	struct ged_cmd_validate_result *result)
{
    return ged_cmd_tree_validate(gedp, &edarb_tree, input, cursor_pos, result);
}
static int
edarb_grammar_analyze(struct ged *gedp, const char *input,
	struct ged_cmd_analysis *analysis)
{
    return ged_cmd_tree_analyze(gedp, &edarb_tree, input, analysis);
}
static char *
edarb_grammar_json(void)
{
    return bu_arg_tree_describe_json(&edarb_tree);
}
static int
edarb_grammar_lint(struct bu_vls *msgs)
{
    return bu_arg_tree_lint(&edarb_tree, msgs);
}
GED_CMD_TREE_HELP(edarb_grammar_help, edarb_tree)
static const struct ged_cmd_grammar edarb_grammar = {
    "edarb", "Apply legacy ARB edit operations", edarb_grammar_validate,
    edarb_grammar_analyze, edarb_grammar_json, edarb_grammar_lint, NULL,
    edarb_grammar_help
};

struct pedit_schema_args {
    int relative;
};
static const struct bu_arg_option pedit_options[] = {
    BU_ARG_FLAG("r", NULL, struct pedit_schema_args, relative, "Apply a relative edit"),
    BU_ARG_OPTION_NULL
};
static const struct bu_arg_operand protate_operands[] = {
    BU_ARG_OPERAND("object", BU_ARG_VALUE_DB_OBJECT, 1, 1, "Primitive object", "ged.db_object"),
    BU_ARG_OPERAND("attribute", BU_ARG_VALUE_STRING, 1, 1, "Primitive attribute", NULL),
    BU_ARG_OPERAND("rotation", BU_ARG_VALUE_VECTOR, 1, 1, "Packed rotation vector", "ged.vector"),
    BU_ARG_OPERAND_NULL
};

static int
pscale_factor_validate(struct bu_vls *UNUSED(msg), const char *arg)
{
    fastf_t factor;
    return _ged_pscale_factor_parse(&factor, arg) ? 0 : -1;
}

static const struct bu_arg_operand pscale_operands[] = {
    BU_ARG_OPERAND("object", BU_ARG_VALUE_DB_OBJECT, 1, 1, "Primitive object", "ged.db_object"),
    BU_ARG_OPERAND("attribute", BU_ARG_VALUE_STRING, 1, 1, "Primitive attribute", NULL),
    BU_ARG_OPERAND_VALIDATE("scale", BU_ARG_VALUE_NUMBER, 1, 1,
	pscale_factor_validate, "Positive scale factor", NULL),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_operand ptranslate_operands[] = {
    BU_ARG_OPERAND("object", BU_ARG_VALUE_DB_OBJECT, 1, 1, "Primitive object", "ged.db_object"),
    BU_ARG_OPERAND("attribute", BU_ARG_VALUE_STRING, 1, 1, "Primitive attribute", NULL),
    BU_ARG_OPERAND("translation", BU_ARG_VALUE_VECTOR, 1, 1, "Packed translation vector", "ged.vector"),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_schema protate_cmd_schema = {
    "protate", "Rotate a primitive attribute", NULL, protate_operands,
    BU_ARG_PARSE_STOP_AT_FIRST_OPERAND, BU_ARG_SCHEMA_CONSTRAINTS(NULL, NULL)
};
static const struct bu_arg_schema pscale_cmd_schema = {
    "pscale", "Scale a primitive attribute", pedit_options, pscale_operands,
    BU_ARG_PARSE_OPTIONS_FIRST, BU_ARG_SCHEMA_CONSTRAINTS(NULL, NULL)
};
static const struct bu_arg_schema ptranslate_cmd_schema = {
    "ptranslate", "Translate a primitive attribute", pedit_options,
    ptranslate_operands, BU_ARG_PARSE_OPTIONS_FIRST, BU_ARG_SCHEMA_CONSTRAINTS(NULL, NULL)
};

#define GED_EDIT_COMMANDS(NX, NXID, GX, GXID) \
    GX(edit, ged_edit_core, GED_CMD_DEFAULT, &edit_grammar) \
    GX(edarb, ged_edarb_core, GED_CMD_DEFAULT, &edarb_grammar) \
    NX(protate, ged_protate_core, GED_CMD_DEFAULT, &protate_cmd_schema) \
    NX(pscale, ged_pscale_core, GED_CMD_DEFAULT, &pscale_cmd_schema) \
    NX(ptranslate, ged_ptranslate_core, GED_CMD_DEFAULT, &ptranslate_cmd_schema) \

GED_DECLARE_COMMAND_SET_WITH_NATIVE_SCHEMA_AND_GRAMMAR(GED_EDIT_COMMANDS)
GED_DECLARE_PLUGIN_MANIFEST_WITH_NATIVE_SCHEMA_AND_GRAMMAR("libged_edit", 1, GED_EDIT_COMMANDS)

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
