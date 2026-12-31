/*                      D B _ M A T C H . C
 * BRL-CAD
 *
 * Copyright (c) 1994-2026 United States Government as represented by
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
/** @addtogroup dbio */
/** @{ */
/** @file librt/db_match.c
 *
 * Routines to determine if a string matches a given pattern.
 *
 */

#include "common.h"

#include "bio.h"

#include "bu/path.h"
#include "vmath.h"
#include "rt/db4.h"
#include "rt/geom.h"
#include "raytrace.h"
#include "librt_private.h"

static void
db_count_reference(struct db_i *dbip, struct directory *parent, struct directory *child,
	const char *name, db_op_t op, const matp_t mat)
{
    if (child)
	++child->d_nref;
    if (BU_PTBL_IS_INITIALIZED(&dbip->i->dbi_update_nref_clbks)) {
	for (size_t i = 0; i < BU_PTBL_LEN(&dbip->i->dbi_update_nref_clbks); ++i) {
	    struct dbi_update_nref_clbk *cb = (struct dbi_update_nref_clbk *)BU_PTBL_GET(&dbip->i->dbi_update_nref_clbks, i);
	    (*cb->f)(dbip, parent, child, name, op, mat, cb->u_data);
	}
    }
}

static void
db_count_refs(struct db_i *dbip, struct rt_comb_internal *comb, union tree *comb_leaf, void *pdp, void *UNUSED(dummy2), void *UNUSED(dummy3), void *UNUSED(dummy4))
{
    db_op_t op = DB_OP_UNION;
    if (comb) RT_CK_COMB(comb);
    RT_CK_TREE(comb_leaf);
    if (comb_leaf->tr_l.tl_op == OP_SUBTRACT)
	op = DB_OP_SUBTRACT;
    if (comb_leaf->tr_l.tl_op == OP_INTERSECT)
	op = DB_OP_INTERSECT;
    db_count_reference(dbip, (struct directory *)pdp,
	    db_lookup(dbip, comb_leaf->tr_l.tl_name, LOOKUP_QUIET),
	    comb_leaf->tr_l.tl_name, op, comb_leaf->tr_l.tl_mat);
}

void
db_update_nref(struct db_i *dbip)
{
    register struct directory *dp;
    struct rt_db_internal intern;
    struct rt_comb_internal *comb;

    RT_CK_DBI(dbip);

    /* First, clear any existing counts */
    FOR_ALL_DIRECTORY_START(dp, dbip)
	dp->d_nref = 0;
    FOR_ALL_DIRECTORY_END;

    /* Do a NULL + union callback to indicate the start of an update cycle */
    for (size_t j = 0; j < BU_PTBL_LEN(&dbip->i->dbi_update_nref_clbks); j++) {
	struct dbi_update_nref_clbk *cb = (struct dbi_update_nref_clbk *)BU_PTBL_GET(&dbip->i->dbi_update_nref_clbks, j);
	(*cb->f)(dbip, NULL, NULL, NULL, DB_OP_UNION, NULL, cb->u_data);
    }

    /* Examine all COMB nodes */
    FOR_ALL_DIRECTORY_START(dp, dbip)

	    /* Only import primitives that can reference another database object. */
	    if (dp->d_major_type == DB5_MAJORTYPE_BRLCAD &&
		    (dp->d_minor_type == ID_EXTRUDE || dp->d_minor_type == ID_REVOLVE ||
		     dp->d_minor_type == ID_DSP || dp->d_minor_type == ID_SUBMODEL)) {
		const char *name = NULL;
		int submodel = 0;
		RT_DB_INTERNAL_INIT(&intern);
		if (rt_db_get_internal(&intern, dp, dbip, NULL) < 0)
		    continue;
		switch (intern.idb_type) {
		    case ID_EXTRUDE:
			name = ((struct rt_extrude_internal *)intern.idb_ptr)->sketch_name;
			break;
		    case ID_REVOLVE:
			name = bu_vls_cstr(&((struct rt_revolve_internal *)intern.idb_ptr)->sketch_name);
			break;
		    case ID_DSP: {
			struct rt_dsp_internal *dsp = (struct rt_dsp_internal *)intern.idb_ptr;
			if (dsp->dsp_datasrc == RT_DSP_SRC_OBJ)
			    name = bu_vls_cstr(&dsp->dsp_name);
			break;
		    }
		    case ID_SUBMODEL: {
			struct rt_submodel_internal *sub = (struct rt_submodel_internal *)intern.idb_ptr;
			if (!bu_vls_strlen(&sub->file)) {
			    name = bu_vls_cstr(&sub->treetop);
			    submodel = 1;
			}
			break;
		    }
		}
		if (name && name[0]) {
		    struct directory *child = RT_DIR_NULL;
		    if (submodel) {
			struct db_full_path path;
			db_full_path_init(&path);
			/* A path depends on its root; combinations enumerate the rest. */
			if (!db_string_to_path(&path, dbip, name) && path.fp_len)
			    child = path.fp_names[0];
			db_free_full_path(&path);
		    } else {
			child = db_lookup(dbip, name, LOOKUP_QUIET);
		    }
		    db_count_reference(dbip, dp, child, name, DB_OP_UNION, NULL);
		}
		rt_db_free_internal(&intern);
	    }
	    if (!(dp->d_flags & RT_DIR_COMB))
		continue;
	    if (rt_db_get_internal(&intern, dp, dbip, NULL) < 0)
		continue;
	    if (intern.idb_type != ID_COMBINATION) {
		bu_log("NOTICE: %s was marked a combination, but isn't one?  Clearing flag\n",
		       dp->d_namep);
		dp->d_flags &= ~RT_DIR_COMB;
		rt_db_free_internal(&intern);
		continue;
	    }
	    comb = (struct rt_comb_internal *)intern.idb_ptr;
	    db_tree_funcleaf(dbip, comb, comb->tree,
			     db_count_refs, (void *)dp,
			     (void *)NULL, (void *)NULL, (void *)NULL);
	    rt_db_free_internal(&intern);
    FOR_ALL_DIRECTORY_END;

    /* Do a NULL + subtraction callback to indicate the end of an update cycle */
    for (size_t j = 0; j < BU_PTBL_LEN(&dbip->i->dbi_update_nref_clbks); j++) {
	struct dbi_update_nref_clbk *cb = (struct dbi_update_nref_clbk *)BU_PTBL_GET(&dbip->i->dbi_update_nref_clbks, j);
	(*cb->f)(dbip, NULL, NULL, NULL, DB_OP_SUBTRACT, NULL, cb->u_data);
    }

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
