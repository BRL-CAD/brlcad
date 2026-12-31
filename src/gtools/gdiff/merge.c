/*                     M E R G E . C
 * BRL-CAD
 *
 * Copyright (c) 2014-2026 United States Government as represented by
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

#include "./gdiff.h"

static void
conflict_attr(struct bu_attribute_value_set *attrs, const char *name,
	const char *side, const char *value)
{
    if (!value)
	return;
    struct bu_vls key = BU_VLS_INIT_ZERO;
    bu_vls_sprintf(&key, "CONFLICT(%s).%s", name, side);
    bu_avs_add(attrs, bu_vls_cstr(&key), value);
    bu_vls_free(&key);
}

/* Apply edits to the selected object's attributes.  Overlaying an AVS
 * alone would leave deleted attributes in the original object. */
static void
merge_attrs(struct bu_attribute_value_set *attrs, const struct bu_ptbl *diffs)
{
    for (size_t i = 0; i < BU_PTBL_LEN(diffs); ++i) {
	const struct diff_avp *avp = (const struct diff_avp *)BU_PTBL_GET(diffs, i);
	switch (avp->state) {
	    case DIFF_ADDED:
		bu_avs_add(attrs, avp->name, avp->left_value ? avp->left_value : avp->right_value);
		break;
	    case DIFF_REMOVED:
		/* The chosen version may already lack this attribute. */
		(void)bu_avs_remove(attrs, avp->name);
		break;
	    case DIFF_CHANGED:
		bu_avs_add(attrs, avp->name, BU_STR_EQUAL(avp->ancestor_value, avp->right_value) ?
			avp->left_value : avp->right_value);
		break;
	    case DIFF_CONFLICT:
		conflict_attr(attrs, avp->name, "ancestor", avp->ancestor_value);
		conflict_attr(attrs, avp->name, "left", avp->left_value);
		conflict_attr(attrs, avp->name, "right", avp->right_value);
		break;
	}
    }
}

static int
write_object(struct db_i *out, const struct directory *source,
	const char *name, struct rt_db_internal *ip, const struct bu_ptbl *diffs)
{
    struct directory *dp = db_diradd(out, name, RT_DIR_PHONY_ADDR, 0,
	    source->d_flags, (void *)&source->d_minor_type);
    if (!dp) {
	rt_db_free_internal(ip);
	return -1;
    }
    merge_attrs(&ip->idb_avs, diffs);
    return rt_db_put_internal(dp, out, ip);
}

static int
copy_version(struct db_i *out, const struct db_i *dbip, const struct directory *dp,
	const struct bu_ptbl *diffs, const char *suffix)
{
    if (!dp || dp->d_major_type == DB5_MAJORTYPE_ATTRIBUTE_ONLY)
	return 0;

    struct rt_db_internal ip = RT_DB_INTERNAL_INIT_ZERO;
    if (rt_db_get_internal(&ip, dp, dbip, NULL) < 0)
	return -1;

    if (!suffix)
	return write_object(out, dp, dp->d_namep, &ip, diffs);

    struct bu_vls name = BU_VLS_INIT_ZERO;
    bu_vls_sprintf(&name, "CONFLICT(%s).%s", dp->d_namep, suffix);
    int ret = write_object(out, dp, bu_vls_cstr(&name), &ip, diffs);
    bu_vls_free(&name);
    return ret;
}

enum merge_source {
    USE_ANCESTOR,
    USE_LEFT,
    USE_RIGHT,
    KEEP_VERSIONS
};

static enum merge_source
merge_source_for(const struct diff_result *dr)
{
    if (dr->param_state == DIFF_ADDED)
	return dr->dp_left ? USE_LEFT : USE_RIGHT;
    if ((dr->param_state & DIFF_CONFLICT) ||
	    (dr->param_state == DIFF_REMOVED && (dr->attr_state & DIFF_CONFLICT)))
	return KEEP_VERSIONS;

    int left_diff = 0, right_diff = 0, left_right_diff = 0;
    for (size_t i = 0; i < BU_PTBL_LEN(dr->param_diffs); ++i) {
	const struct diff_avp *avp = (const struct diff_avp *)BU_PTBL_GET(dr->param_diffs, i);
	if (!BU_STR_EQUAL(avp->left_value, avp->right_value)) left_right_diff = 1;
	if (!BU_STR_EQUAL(avp->ancestor_value, avp->left_value)) left_diff = 1;
	if (!BU_STR_EQUAL(avp->ancestor_value, avp->right_value)) right_diff = 1;
    }
    if (left_diff && right_diff && left_right_diff)
	return KEEP_VERSIONS;
    if (left_diff)
	return USE_LEFT;
    if (right_diff)
	return USE_RIGHT;
    return USE_ANCESTOR;
}

static int
merge_object(struct db_i *out, const struct diff_result *dr,
	struct db_i *left, struct db_i *ancestor, struct db_i *right)
{
    const struct bu_ptbl *attrs = dr->attr_diffs;
    if (dr->param_state == DIFF_REMOVED && !(dr->attr_state & DIFF_CONFLICT))
	return 0;
    switch (merge_source_for(dr)) {
	case USE_ANCESTOR:
	    return copy_version(out, ancestor, dr->dp_ancestor, attrs, NULL);
	case USE_LEFT:
	    return copy_version(out, left, dr->dp_left, attrs, NULL);
	case USE_RIGHT:
	    return copy_version(out, right, dr->dp_right, attrs, NULL);
	case KEEP_VERSIONS:
	    if (copy_version(out, left, dr->dp_left, attrs, "left") < 0 ||
		    copy_version(out, right, dr->dp_right, attrs, "right") < 0)
		return -1;
	    return copy_version(out, ancestor, dr->dp_ancestor, attrs, "ancestor");
    }
    return -1;
}

int
diff3_merge(struct db_i *left_dbip, struct db_i *ancestor_dbip, struct db_i *right_dbip,
       struct diff_state *state, struct bu_ptbl *results)
{
    if (!state->merge)
	return 0;
    const char *path = bu_vls_cstr(state->merge_file);
    if (!bu_vls_strlen(state->merge_file) || bu_file_exists(path, NULL))
	return -1;
    bu_log("Merging into %s\n", path);
    struct db_i *out = db_create(path, BRLCAD_DB_FORMAT_LATEST);
    if (!out)
	return -1;

    int ret = 0;
    for (size_t i = 0; i < BU_PTBL_LEN(results); ++i) {
	const struct diff_result *dr = (const struct diff_result *)BU_PTBL_GET(results, i);
	if (merge_object(out, dr, left_dbip, ancestor_dbip, right_dbip) < 0) {
	    bu_log("Unable to merge %s\n", dr->obj_name);
	    ret = -1;
	    break;
	}
    }
    db_close(out);
    return ret;
}




/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
