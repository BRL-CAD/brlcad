/*                 D B _ F U L L P A T H . C P P
 * BRL-CAD
 *
 * Copyright (c) 1990-2026 United States Government as represented by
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
/** @file librt/db_fullpath.cpp
 *
 * Routines to manipulate "db_full_path" structures
 *
 */

#include "common.h"

#include <limits.h>
#include <math.h>
#include <string.h>

#include <string>
#include <vector>

#include "bio.h"

#include "vmath.h"
#include "bu/color.h"
#include "bu/arg.h"
#include "raytrace.h"
#include "./librt_private.h"


void
db_full_path_init(struct db_full_path *pathp)
{
    if (!pathp)
	return;

    pathp->fp_len = 0;
    pathp->fp_maxlen = 0;
    pathp->fp_names = (struct directory **)NULL;
    pathp->fp_bool = (int *)NULL;
    pathp->fp_cinst = (int *)NULL;
    pathp->magic = DB_FULL_PATH_MAGIC;
}


void
db_add_node_to_full_path(struct db_full_path *pp, struct directory *dp)
{
    RT_CK_FULL_PATH(pp);

    if (!dp)
	return;

    RT_CK_DIR(dp);

    if (pp->fp_maxlen <= 0) {
	pp->fp_maxlen = 32;
	pp->fp_names = (struct directory **)bu_malloc(
	    pp->fp_maxlen * sizeof(struct directory *),
	    "db_full_path array");
	pp->fp_bool = (int *)bu_calloc(
	    pp->fp_maxlen, sizeof(int),
	    "db_full_path bool array");
	pp->fp_cinst = (int *)bu_calloc(
	    pp->fp_maxlen, sizeof(int),
	    "db_full_path comb index array");
    } else if (pp->fp_len >= pp->fp_maxlen) {
	pp->fp_maxlen *= 4;
	pp->fp_names = (struct directory **)bu_realloc(
	    (char *)pp->fp_names,
	    pp->fp_maxlen * sizeof(struct directory *),
	    "enlarged db_full_path array");
	pp->fp_bool = (int *)bu_realloc(
	    (char *)pp->fp_bool,
	    pp->fp_maxlen * sizeof(int),
	    "enlarged db_full_path bool array");
	pp->fp_cinst = (int *)bu_realloc(
	    (char *)pp->fp_cinst,
	    pp->fp_maxlen * sizeof(int),
	    "enlarged db_full_path cinst array");
	// realloc does NOT initialize new memory, and
	// we rely on unset fp_cinst values being zero
	for (size_t i = pp->fp_len; i < pp->fp_maxlen; i++)
	    pp->fp_cinst[i] = 0;
    }
    pp->fp_names[pp->fp_len++] = dp;
}


void
db_dup_full_path(struct db_full_path *newp, const struct db_full_path *oldp)
{
    RT_CK_FULL_PATH(newp);
    RT_CK_FULL_PATH(oldp);

    newp->fp_maxlen = oldp->fp_maxlen;
    newp->fp_len = oldp->fp_len;
    if (oldp->fp_len <= 0) {
	newp->fp_names = (struct directory **)0;
	newp->fp_bool = (int *)0;
	newp->fp_cinst = (int *)0;
	return;
    }
    newp->fp_names = (struct directory **)bu_malloc(
	newp->fp_maxlen * sizeof(struct directory *),
	"db_full_path array (duplicate)");
    memcpy((char *)newp->fp_names, (char *)oldp->fp_names, newp->fp_len * sizeof(struct directory *));
    newp->fp_bool = (int *)bu_malloc(
	newp->fp_maxlen * sizeof(int),
	"db_full_path bool array (duplicate)");
    memcpy((char *)newp->fp_bool, (char *)oldp->fp_bool, newp->fp_len * sizeof(int));
    newp->fp_cinst = (int *)bu_calloc(
	newp->fp_maxlen, sizeof(int),
	"db_full_path cinst array (duplicate)");
    memcpy((char *)newp->fp_cinst, (char *)oldp->fp_cinst, newp->fp_len * sizeof(int));
}


void
db_extend_full_path(struct db_full_path *pathp, size_t incr)
{
    size_t newlen;

    RT_CK_FULL_PATH(pathp);

    if (pathp->fp_maxlen <= 0) {
	pathp->fp_len = 0;
	pathp->fp_maxlen = incr;
	pathp->fp_names = (struct directory **)bu_malloc(
	    pathp->fp_maxlen * sizeof(struct directory *),
	    "empty fp_names extension");
	pathp->fp_bool = (int *)bu_malloc(
	    pathp->fp_maxlen * sizeof(int),
	    "empty fp_bool bool extension");
	pathp->fp_cinst = (int *)bu_calloc(
	    pathp->fp_maxlen, sizeof(int),
	    "empty fp_cinst cinst extension");
	return;
    }

    newlen = pathp->fp_len + incr;
    if (pathp->fp_maxlen < newlen) {
	pathp->fp_maxlen = newlen+1;
	pathp->fp_names = (struct directory **)bu_realloc(
	    (char *)pathp->fp_names,
	    pathp->fp_maxlen * sizeof(struct directory *),
	    "fp_names extension");
	pathp->fp_bool = (int *)bu_realloc(
	    (char *)pathp->fp_bool,
	    pathp->fp_maxlen * sizeof(int),
	    "fp_names bool extension");
	pathp->fp_cinst = (int *)bu_realloc(
		(char *)pathp->fp_cinst,
		pathp->fp_maxlen * sizeof(int),
		"fp_names cinst extension");
	// realloc does NOT initialize new memory, and
	// we rely on unset fp_cinst values being zero
	for (size_t i = pathp->fp_len; i < pathp->fp_maxlen; i++)
	    pathp->fp_cinst[i] = 0;
    }
}


void
db_append_full_path(struct db_full_path *dest, const struct db_full_path *src)
{
    if (!src)
	return;

    RT_CK_FULL_PATH(dest);
    RT_CK_FULL_PATH(src);

    db_extend_full_path(dest, src->fp_len);
    memcpy((char *)&dest->fp_names[dest->fp_len],
	   (char *)&src->fp_names[0],
	   src->fp_len * sizeof(struct directory *));
    memcpy((char *)&dest->fp_bool[dest->fp_len],
	   (char *)&src->fp_bool[0],
	   src->fp_len * sizeof(int));
    memcpy((char *)&dest->fp_cinst[dest->fp_len],
	   (char *)&src->fp_cinst[0],
	   src->fp_len * sizeof(int));
    dest->fp_len += src->fp_len;
}


void
db_dup_path_tail(struct db_full_path *newp, const struct db_full_path *oldp, b_off_t start)
{
    RT_CK_FULL_PATH(newp);
    RT_CK_FULL_PATH(oldp);

    if (start < 0 || (size_t)start > oldp->fp_len-1)
	bu_bomb("db_dup_path_tail: start offset out of range\n");

    newp->fp_maxlen = newp->fp_len = oldp->fp_len - start;
    if (newp->fp_len <= 0) {
	newp->fp_names = (struct directory **)0;
	newp->fp_bool = (int *)0;
	return;
    }
    newp->fp_names = (struct directory **)bu_malloc(
	newp->fp_maxlen * sizeof(struct directory *),
	"db_full_path array (duplicate)");
    memcpy((char *)newp->fp_names, (char *)&oldp->fp_names[start], newp->fp_len * sizeof(struct directory *));
    newp->fp_bool = (int *)bu_malloc(
	newp->fp_maxlen * sizeof(int),
	"db_full_path bool array (duplicate)");
    memcpy((char *)newp->fp_bool, (char *)&oldp->fp_bool[start], newp->fp_len * sizeof(int));
    newp->fp_cinst = (int *)bu_calloc(
	newp->fp_maxlen, sizeof(int),
	"db_full_path cinst array (duplicate)");
    memcpy((char *)newp->fp_cinst, (char *)&oldp->fp_cinst[start], newp->fp_len * sizeof(int));
}


char *
db_path_to_string(const struct db_full_path *pp)
{
    char *buf = NULL;
    struct bu_vls vls = BU_VLS_INIT_ZERO;
    db_path_to_vls(&vls, pp);
    if (bu_vls_strlen(&vls))
	buf = bu_strdup(bu_vls_cstr(&vls));
    bu_vls_free(&vls);
    return buf;
}


void
db_path_to_vls(struct bu_vls *str, const struct db_full_path *pp)
{
    size_t i;

    if (!pp || !str)
	return;

    BU_CK_VLS(str);
    RT_CK_FULL_PATH(pp);

    for (i = 0; i < pp->fp_len; i++) {
	bu_vls_putc(str, '/');
	if (pp->fp_names[i]) {
	    if (UNLIKELY(pp->fp_cinst[i])) {
		bu_vls_printf(str, "%s@%d", pp->fp_names[i]->d_namep, pp->fp_cinst[i]);
	    } else {
	    bu_vls_strcat(str, pp->fp_names[i]->d_namep);
	    }
	} else {
	    bu_vls_strcat(str, "**NULL**");
    }
}
}

void
db_fullpath_to_vls(struct bu_vls *vls, const struct db_full_path *full_path, const struct db_i *dbip, int fp_flags)
{
    size_t i;
    int type;
    const struct bn_tol tol = BN_TOL_INIT_TOL;

    if (!full_path || full_path->fp_len == 0)
	return;

    BU_CK_VLS(vls);
    RT_CK_FULL_PATH(full_path);

    if (full_path->fp_names == NULL) {
	bu_vls_strcat(vls, "**NULL**");
	return;
    }

    if ((fp_flags & DB_FP_PRINT_TYPE) && !dbip) {
	bu_log("WARNING: requested object type printing, but database is unavailable\n\tObject types will not be printed!");
    }

    for (i = 0; i < full_path->fp_len; i++) {
	bu_vls_putc(vls, '/');
	if (fp_flags & DB_FP_PRINT_BOOL) {
	    switch (full_path->fp_bool[i]) {
		case 2:
		    bu_vls_strcat(vls, "u ");
		    break;
		case 3:
		    bu_vls_strcat(vls, "+ ");
		    break;
		case 4:
		    bu_vls_strcat(vls, "- ");
		    break;
	    }
	}
	bu_vls_strcat(vls, full_path->fp_names[i]->d_namep);
	if (fp_flags & DB_FP_PRINT_COMB_INDEX) {
	    if (full_path->fp_cinst[i])
		bu_vls_printf(vls, "@%d", full_path->fp_cinst[i]);
	}

	if ((fp_flags & DB_FP_PRINT_TYPE) && dbip) {
	    struct rt_db_internal intern;
	    if (!(rt_db_get_internal(&intern, full_path->fp_names[i], dbip, NULL) < 0)) {
		    bu_vls_putc(vls, '(');
		    switch (intern.idb_minor_type) {
			case DB5_MINORTYPE_BRLCAD_ARB8:
			    type = rt_arb_std_type(&intern, &tol);
			    switch (type) {
				case 4:
				    bu_vls_strcat(vls, "arb4");
				    break;
				case 5:
				    bu_vls_strcat(vls, "arb5");
				    break;
				case 6:
				    bu_vls_strcat(vls, "arb6");
				    break;
				case 7:
				    bu_vls_strcat(vls, "arb7");
				    break;
				case 8:
				    bu_vls_strcat(vls, "arb8");
				    break;
				default:
				    break;
			    }
			    break;
			case DB5_MINORTYPE_BRLCAD_COMBINATION:
			    if (full_path->fp_names[i]->d_flags & RT_DIR_REGION) {
				bu_vls_putc(vls, 'r');
			    } else {
				bu_vls_putc(vls, 'c');
			    }
			    break;
			default:
			    bu_vls_strcat(vls, intern.idb_meth->ft_label);
			    break;
		    }

		bu_vls_putc(vls, ')');
		rt_db_free_internal(&intern);
	    }
	}

    }
}


void
db_pr_full_path(const char *msg, const struct db_full_path *pathp)
{
    char *sofar;

    if (!msg)
	msg = "FULL PATH: ";

    if (pathp) {
	sofar = db_path_to_string(pathp);
	bu_log("%s%s\n", msg, sofar);
	bu_free(sofar, "path string");
    } else {
	bu_log("%s**NULL**\n", msg);
    }

}


static int
_db_comb_instance(matp_t m, int *icnt, int *bval, int bool_val, const struct db_i *dbip, union tree *tp, const char *cp, int itarget)
{
    int ret;
    if (!tp) return 0;

    RT_CHECK_DBI(dbip);
    RT_CK_TREE(tp);

    switch (tp->tr_op) {
	case OP_DB_LEAF:
	    if (!BU_STR_EQUAL(cp, tp->tr_l.tl_name))
		return 0;               /* NO-OP */
	    if (UNLIKELY(dbip->i->dbi_use_comb_instance_ids)) {
		// Have a name match, is this the right instance
		if (itarget == *icnt) {
		    (*bval) = bool_val;
		    if (tp->tr_l.tl_mat && m)
			MAT_COPY(m, tp->tr_l.tl_mat);
		    return 1;
		} else {
		    (*icnt)++;
		    return 0;
		}
	    } else {
		if (tp->tr_l.tl_mat && m)
		    MAT_COPY(m, tp->tr_l.tl_mat);
		return 1;
	    }
	case OP_UNION:
	case OP_INTERSECT:
	case OP_SUBTRACT:
	case OP_XOR:
	    ret = _db_comb_instance(m, icnt, bval, OP_UNION, dbip, tp->tr_b.tb_left, cp, itarget);
	    if (ret)
		return ret;
	    return _db_comb_instance(m, icnt, bval, tp->tr_op, dbip, tp->tr_b.tb_right, cp, itarget);
	default:
	    bu_log("_db_comb_instance: bad op %d\n", tp->tr_op);
	    bu_bomb("_db_comb_instance\n");
    }

    return 0;
}

int
db_comb_has_instance(int *bval, const struct db_i *dbip, struct directory *cdp, struct directory *dp, int itarget)
{
    RT_CK_DBI(dbip);

    if (!(cdp->d_flags & RT_DIR_COMB))
	return 0;

    struct rt_db_internal in;
    struct rt_comb_internal *comb;
    if (rt_db_get_internal(&in, cdp, dbip, NULL) < 0)
	return 0;
    comb = (struct rt_comb_internal *)in.idb_ptr;
    RT_CK_COMB(comb);

    int icnt = 0;
    int has_inst = _db_comb_instance(NULL, &icnt, bval, OP_UNION, dbip, comb->tree, dp->d_namep, itarget);
    rt_db_free_internal(&in);
    return has_inst;
}

static struct directory *
dp_instance(int *comb_instance_index, const struct db_i *dbip, const char *cp)
{
    struct directory *dp = RT_DIR_NULL;
    char *lcp = bu_strdup(cp);
    char *atp = strchr(lcp, '@');
    if (atp) {
	*atp = '\0';
	atp++;
	if (!bu_arg_integer_from_str(NULL, comb_instance_index, atp, 0)) {
	    bu_log("invalid comb instance index: %s\n", atp);
	    bu_free(lcp, "lcp");
	    return dp;
	}
	dp = db_lookup(dbip, lcp, LOOKUP_NOISY);
    }
    bu_free(lcp, "lcp");
    return dp;
}


struct db_full_path_text_component {
    std::string name;
    int cinst = 0;
};


/*
 * Decode one textual component.  This is deliberately stricter than the
 * general-purpose bu_str_unescape() helpers: only the escapes defined by the
 * full-path grammar are accepted, so misspelled paths are not silently
 * redirected to another database object.
 */
static int
db_full_path_decode_component(std::vector<db_full_path_text_component> &components,
			      const char *&cursor)
{
    db_full_path_text_component component;
    bool has_instance = false;

    while (*cursor && *cursor != '/') {
	char c = *cursor++;
	if (c == '\\') {
	    c = *cursor++;
	    if (c != '\\' && c != '/' && c != '@')
		return DB_FULL_PATH_SYNTAX;
	    component.name.push_back(c);
	    continue;
	}

	if (c != '@') {
	    component.name.push_back(c);
	    continue;
	}

	if (has_instance || component.name.empty() || *cursor < '0' || *cursor > '9')
	    return DB_FULL_PATH_SYNTAX;

	has_instance = true;
	unsigned int value = 0;
	while (*cursor >= '0' && *cursor <= '9') {
	    unsigned int digit = (unsigned int)(*cursor - '0');
	    if (value > ((unsigned int)INT_MAX - digit) / 10)
		return DB_FULL_PATH_SYNTAX;
	    value = value * 10 + digit;
	    cursor++;
	}
	if (*cursor && *cursor != '/')
	    return DB_FULL_PATH_SYNTAX;
	component.cinst = (int)value;
	break;
    }

    if (component.name.empty())
	return DB_FULL_PATH_SYNTAX;

    components.push_back(component);
    return DB_FULL_PATH_OK;
}


int
db_full_path_encode(struct bu_vls *out, const struct db_full_path *path)
{
    if (!out || !path || path->magic != DB_FULL_PATH_MAGIC)
	return DB_FULL_PATH_INVALID;
    if (path->fp_len > path->fp_maxlen)
	return DB_FULL_PATH_INVALID;
    if (path->fp_len && (!path->fp_names || !path->fp_cinst))
	return DB_FULL_PATH_INVALID;

    struct bu_vls encoded = BU_VLS_INIT_ZERO;
    bu_vls_putc(&encoded, '/');
    for (size_t i = 0; i < path->fp_len; i++) {
	const struct directory *dp = path->fp_names[i];
	if (!dp || !dp->d_namep || !dp->d_namep[0] || path->fp_cinst[i] < 0 ||
	    (i == 0 && path->fp_cinst[i] != 0)) {
	    bu_vls_free(&encoded);
	    return DB_FULL_PATH_INVALID;
	}
	if (i)
	    bu_vls_putc(&encoded, '/');
	for (const char *c = dp->d_namep; *c; c++) {
	    if (*c == '\\' || *c == '/' || *c == '@')
		bu_vls_putc(&encoded, '\\');
	    bu_vls_putc(&encoded, *c);
	}
	if (i && path->fp_cinst[i])
	    bu_vls_printf(&encoded, "@%d", path->fp_cinst[i]);
    }

    bu_vls_sprintf(out, "%s", bu_vls_cstr(&encoded));
    bu_vls_free(&encoded);
    return DB_FULL_PATH_OK;
}


int
db_full_path_decode(struct db_full_path *out, const struct db_i *dbip, const char *pathstr)
{
    if (!out || !dbip || !pathstr || out->magic != DB_FULL_PATH_MAGIC)
	return DB_FULL_PATH_INVALID;
    if (!pathstr[0])
	return DB_FULL_PATH_SYNTAX;

    RT_CK_DBI(dbip);

    const char *cursor = pathstr;
    if (*cursor == '/')
	cursor++;

    std::vector<db_full_path_text_component> components;
    if (*cursor) {
	while (*cursor) {
	    int ret = db_full_path_decode_component(components, cursor);
	    if (ret != DB_FULL_PATH_OK)
		return ret;
	    if (!*cursor)
		break;
	    cursor++;
	    if (!*cursor)
		return DB_FULL_PATH_SYNTAX;
	}
    }

    struct db_full_path decoded = DB_FULL_PATH_INIT_ZERO;
    for (size_t i = 0; i < components.size(); i++) {
	const db_full_path_text_component &component = components[i];
	struct directory *dp = db_lookup(dbip, component.name.c_str(), LOOKUP_QUIET);
	if (dp == RT_DIR_NULL) {
	    db_free_full_path(&decoded);
	    return DB_FULL_PATH_LOOKUP;
	}

	int bool_op = OP_UNION;
	if (i) {
	    struct directory *parent = DB_FULL_PATH_CUR_DIR(&decoded);
	    if (component.cinst && !dbip->i->dbi_use_comb_instance_ids) {
		db_free_full_path(&decoded);
		return DB_FULL_PATH_INSTANCE;
	    }
	    if (!db_comb_has_instance(&bool_op, dbip, parent, dp, component.cinst)) {
		db_free_full_path(&decoded);
		return component.cinst ? DB_FULL_PATH_INSTANCE : DB_FULL_PATH_RELATION;
	    }
	} else if (component.cinst) {
	    db_free_full_path(&decoded);
	    return DB_FULL_PATH_INSTANCE;
	}

	db_add_node_to_full_path(&decoded, dp);
	DB_FULL_PATH_SET_CUR_BOOL(&decoded, bool_op);
	DB_FULL_PATH_SET_CUR_COMB_INST(&decoded, component.cinst);
    }

    db_free_full_path(out);
    *out = decoded;
    return DB_FULL_PATH_OK;
}

int
_db_string_to_path(struct db_full_path *pp, const struct db_i *dbip, const char *str, int noisy)
{
    char *cp;
    char *slashp;
    struct directory *dp;
    char *copy;
    size_t nslash = 0;
    int ret = 0;
    size_t len;

    /* assume NULL str is '/' */
    if (!str) {
	db_full_path_init(pp);
	return 0;
    }

    /* A literal object name wins unless a leading slash explicitly requests
     * hierarchy parsing.  Although slash-containing names are discouraged,
     * old databases containing them must remain editable. */
    if (*str != '/') {
	dp = _db_lookup_exact(dbip, str);
	if (dp != RT_DIR_NULL) {
	    db_full_path_init(pp);
	    db_add_node_to_full_path(pp, dp);
	    return 0;
	}
    }

    while (*str == '/') str++; /* strip off leading slashes */
    if (*str == '\0') {
	/* Path of a lone slash */
	db_full_path_init(pp);
	return 0;
    }

    copy = bu_strdup(str);

    /* eliminate all trailing slashes */
    len = strlen(copy);
    while (copy[len - 1] == '/') {
	copy[len - 1] = '\0';
	--len;
    }

    cp = copy;
    while (*cp) {
	if ((slashp = strchr(cp, '/')) == NULL) break;
	nslash++;
	cp = slashp+1;
    }

    /* Make a path structure just big enough */
    pp->magic = DB_FULL_PATH_MAGIC;
    pp->fp_maxlen = pp->fp_len = nslash+1;
    pp->fp_names = (struct directory **)bu_malloc(
	pp->fp_maxlen * sizeof(struct directory *),
	"db_string_to_path path array");
    pp->fp_bool = (int *)bu_calloc(
	pp->fp_maxlen, sizeof(int),
	"db_string_to_path bool array");
    pp->fp_cinst = (int *)bu_calloc(
	    pp->fp_maxlen, sizeof(int),
	    "db_string_to_path cinst array");

    RT_CK_DBI(dbip);

    /* Build up path array */
    cp = copy;
    nslash = 0;
    while (*cp) {
	if ((slashp = strchr(cp, '/')) == NULL) {
	    /* Last element of string, has no trailing slash */
	    slashp = cp + strlen(cp) - 1;
	} else {
	    *slashp = '\0';
	}
	int bool_op = 2; // default to union
	int comb_instance_index = 0;
	dp = db_lookup(dbip, cp, LOOKUP_QUIET);
	if (UNLIKELY(dbip->i->dbi_use_comb_instance_ids)) {
	    if (dp == RT_DIR_NULL)
		dp = dp_instance(&comb_instance_index, dbip, cp);
	}
	if (dp == RT_DIR_NULL) {
	    if (noisy)
		bu_log("db_string_to_path() of '%s' failed on '%s'\n", str, cp);
	    ret = -1; /* FAILED */
	    /* Fall through, storing null dp in this location */
	} else {
	    // db_lookup isn't enough by itself - we also need to check that
	    // the parent comb (if there is one) does in fact contain the specified instance
	    // of the dp
	    if (nslash > 0 && pp->fp_names[nslash -1] != RT_DIR_NULL) {
		// TODO - according to perf db_comb_has_instance is slow, at
		// least as currently implemented...  CY 2022-08-09
		if (!db_comb_has_instance(&bool_op, dbip, pp->fp_names[nslash -1], dp, comb_instance_index)) {
		    // NOT falling through here, since we do have a dp but it's
		    // not under the parent
		    if (noisy)
			bu_log("db_string_to_path() failed: '%s@%d' is not a child of '%s'\n", dp->d_namep, comb_instance_index, pp->fp_names[nslash -1]->d_namep);
		    pp->fp_names[nslash++] = RT_DIR_NULL;
		    cp = slashp+1;
		    ret = -1; /* FAILED */
		    continue;
		}
	    }
	}
	DB_FULL_PATH_SET_BOOL(pp, nslash, bool_op);
	DB_FULL_PATH_SET_COMB_INST(pp, nslash, comb_instance_index);
	pp->fp_names[nslash++] = dp;
	cp = slashp+1;
    }
    BU_ASSERT(nslash == pp->fp_len);
    bu_free(copy, "db_string_to_path() duplicate string");
    return ret;
}


int
db_string_to_path(struct db_full_path *pp, const struct db_i *dbip, const char *str)
{
    return _db_string_to_path(pp, dbip, str, LOOKUP_NOISY);
}


int
db_argv_to_path(struct db_full_path *pp, struct db_i *dbip, int argc, const char *const *argv)
{
    struct directory *dp;
    int ret = 0;
    int i;

    if (!pp)
	return -1;

    /* Make a path structure just big enough */
    pp->magic = DB_FULL_PATH_MAGIC;
    pp->fp_maxlen = pp->fp_len = argc;
    pp->fp_names = (struct directory **)bu_malloc(
	pp->fp_maxlen * sizeof(struct directory *),
	"db_argv_to_path path array");
    pp->fp_bool = (int *)bu_calloc(
	pp->fp_maxlen, sizeof(int),
	"db_argv_to_path bool array");
    pp->fp_cinst = (int *)bu_calloc(
	pp->fp_maxlen, sizeof(int),
	"db_argv_to_path cinst array");

    RT_CK_DBI(dbip);

    for (i = 0; i<argc; i++) {
	int bool_op = 2; // default to union
	int comb_instance_index = 0;
	dp = db_lookup(dbip, argv[i], LOOKUP_QUIET);
	if (UNLIKELY(dbip->i->dbi_use_comb_instance_ids)) {
	    if (dp == RT_DIR_NULL)
		dp = dp_instance(&comb_instance_index, dbip, argv[i]);
	}
	if (dp == RT_DIR_NULL) {
	    bu_log("db_fp_from_argv() failed on element %d='%s'\n", i, argv[i]);
	    ret = -1; /* FAILED */
	    /* Fall through, storing null dp in this location */
	} else {
	    // db_lookup isn't enough by itself - we also need to check that
	    // the parent comb (if there is one) does in fact contain the specified instance
	    // of the dp
	    if (i > 0 && pp->fp_names[i -1] != RT_DIR_NULL) {
		if (!db_comb_has_instance(&bool_op, dbip, pp->fp_names[i-1], dp, comb_instance_index)) {
		    // NOT falling through here, since we do have a dp but it's
		    // not under the parent
		    bu_log("db_fp_from_argv() failed: '%s@%d' is not a child of '%s'\n", dp->d_namep, comb_instance_index, pp->fp_names[i-1]->d_namep);
		    pp->fp_names[i] = RT_DIR_NULL;
		    ret = -1; /* FAILED */
		    continue;
		}
	}
	}
	DB_FULL_PATH_SET_BOOL(pp, i, bool_op);
	DB_FULL_PATH_SET_COMB_INST(pp, i, comb_instance_index);
	pp->fp_names[i] = dp;
    }
    return ret;
}


void
db_free_full_path(struct db_full_path *pp)
{
    if (!pp)
	return;

    RT_CK_FULL_PATH(pp);

    if (pp->fp_maxlen > 0) {
	if (pp->fp_names)
	    bu_free((char *)pp->fp_names, "db_full_path array");
	if (pp->fp_bool)
	    bu_free((char *)pp->fp_bool, "db_full_path bool array");
	if (pp->fp_cinst)
	    bu_free((char *)pp->fp_cinst, "db_full_path cinst array");
    }
    pp->fp_maxlen = pp->fp_len = 0;
    pp->fp_names = (struct directory **)0;
    pp->fp_bool = (int *)0;
    pp->fp_cinst = (int *)0;
}


int
db_identical_full_paths(const struct db_full_path *a, const struct db_full_path *b)
{
    long i;

    if (!a && !b)
	return 1;
    else if (!a || !b)
	return 0;

    RT_CK_FULL_PATH(a);
    RT_CK_FULL_PATH(b);
    BU_ASSERT(a->fp_len < LONG_MAX);

    if (a->fp_len != b->fp_len) return 0;

    for (i = a->fp_len-1; i >= 0; i--) {
	if (a->fp_names[i] != b->fp_names[i]) return 0;
	if (a->fp_cinst[i] != b->fp_cinst[i]) return 0;
    }
    return 1;
}


int
db_full_path_subset(
    const struct db_full_path *a,
    const struct db_full_path *b,
    const int skip_first)
{
    size_t i = 0;

    RT_CK_FULL_PATH(a);
    RT_CK_FULL_PATH(b);

    if (b->fp_len > a->fp_len)
	return 0;

    if (skip_first)
	i = 1;
    else
	i = 0;

    for (; i < a->fp_len; i++) {
	size_t j;

	if (a->fp_names[i] != b->fp_names[0])
	    continue;

	if (a->fp_cinst[i] != b->fp_cinst[0])
	    continue;

	/* First element matches, check remaining length */
	if (b->fp_len > a->fp_len - i)
	    return 0;

	/* Check remainder of 'b' */
	for (j = 1; j < b->fp_len; j++) {
	    if (a->fp_names[i+j] != b->fp_names[j]) goto step;
	    if (a->fp_cinst[i+j] != b->fp_cinst[j]) goto step;
	}

	/* 'b' is a proper subset */
	return 1;

    step:
	;
    }
    return 0;
}


int
db_full_path_match_top(
    const struct db_full_path *a,
    const struct db_full_path *b)
{
    size_t i;

    RT_CK_FULL_PATH(a);
    RT_CK_FULL_PATH(b);

    if (a->fp_len > b->fp_len) return 0;

    for (i = 0; i < a->fp_len; i++) {
	if (a->fp_names[i] != b->fp_names[i]) return 0;
	if (a->fp_cinst[i] != b->fp_cinst[i]) return 0;
    }

    return 1;
}


int
db_full_path_search(const struct db_full_path *a, const struct directory *dp)
{
    long i;

    if (!dp)
	return 0;

    RT_CK_FULL_PATH(a);
    RT_CK_DIR(dp);
    BU_ASSERT(a->fp_len < LONG_MAX);

    for (i = a->fp_len-1; i >= 0; i--) {
	if (a->fp_names[i] == dp) return 1;
    }
    return 0;
}

int
cyclic_path(const struct db_full_path *fp, const char *test_name, long int depth)
{
    if (!test_name || !fp || depth < 0)
	return 0;

    /* Check the path starting at depth to see if we have a match. */
    while (depth >= 0) {
	if (BU_STR_EQUAL(test_name, fp->fp_names[depth]->d_namep)) {
	    return 1;
	}
	depth--;
    }

    /* not cyclic */
    return 0;
}

int
db_full_path_cyclic(const struct db_full_path *fp, const char *lname, int full_check)
{
    long int depth;
    const char *test_name;
    const struct directory *dp;

    if (!fp)
	return 0;

    RT_CK_FULL_PATH(fp);

    depth = fp->fp_len - 1;

    if (!full_check) {
	if (lname) {
	    test_name = lname;
	} else {
	    dp = DB_FULL_PATH_CUR_DIR(fp);
	    if (!dp)
		return 0;

	    test_name = dp->d_namep;
	    depth--;
	}

	return cyclic_path(fp, test_name, depth);
    }

    /* full_check is set - check everything */
    if (lname) {
	if (cyclic_path(fp, lname, depth)) return 1;
    }


    /* Check each element in the path against all elements
     * above it - the first instance of a cycle ends
     * the check. */
    while (depth > 0) {
	test_name = fp->fp_names[depth]->d_namep;
	depth--;
	if (cyclic_path(fp, test_name, depth)) return 1;
    }

    /* not cyclic */
    return 0;
}


/* If an instance other than the default was specified, we need
 * to walk the comb tree to get to that specific matrix.  Reuse
 * the _db_comb_instance logic. */
static int
_comb_instance_matrix(matp_t m, const struct db_i *dbip, struct directory *cdp, struct directory *dp, int itarget)
{
    RT_CK_DBI(dbip);

    if (!(cdp->d_flags & RT_DIR_COMB))
	return 0;

    struct rt_db_internal in;
    struct rt_comb_internal *comb;
    if (rt_db_get_internal(&in, cdp, dbip, NULL) < 0)
	return 0;
    comb = (struct rt_comb_internal *)in.idb_ptr;
    RT_CK_COMB(comb);

    int bval = 0;
    int icnt = 0;
    int ret = _db_comb_instance(m, &icnt, &bval, OP_UNION, dbip, comb->tree, dp->d_namep, itarget);
    rt_db_free_internal(&in);
    return ret;
}

int
db_path_to_mat(
	struct db_i *dbip,
	struct db_full_path *pathp,
	mat_t mat,          /* result */
	int depth           /* number of arcs */
	)
{
    if (!pathp || !dbip || depth < 0)
	return 0;

    mat_t all_m = MAT_INIT_IDN;
    mat_t mtmp = MAT_INIT_IDN;
    for (size_t i = 1; i < pathp->fp_len; i++) {
	mat_t cur_m = MAT_INIT_IDN;
	if (depth && i > (size_t)depth)
	    break;
	struct directory *cdp = pathp->fp_names[i-1];
	struct directory *dp = pathp->fp_names[i];
	if (!cdp || !dp)
	    return 0;
	if (!_comb_instance_matrix(cur_m, dbip, cdp, dp, pathp->fp_cinst[i]))
	    return 0;
	bn_mat_mul(mtmp, all_m, cur_m);
	MAT_COPY(all_m, mtmp);
    }

    MAT_COPY(mat, all_m);
    return 1;
}

/* If an instance other than the default was specified, we need
 * to walk the comb tree to get to that specific matrix.  Reuse
 * the _db_comb_instance logic. */
static int
_comb_instance_bool_op(int *bval, const struct db_i *dbip, struct directory *cdp, struct directory *dp, int itarget)
{
    RT_CK_DBI(dbip);

    if (!(cdp->d_flags & RT_DIR_COMB))
	return 0;

    struct rt_db_internal in;
    struct rt_comb_internal *comb;
    if (rt_db_get_internal(&in, cdp, dbip, NULL) < 0)
	return 0;
    comb = (struct rt_comb_internal *)in.idb_ptr;
    RT_CK_COMB(comb);

    int icnt = 0;
    int ret = _db_comb_instance(NULL, &icnt, bval, OP_UNION, dbip, comb->tree, dp->d_namep, itarget);
    rt_db_free_internal(&in);
    return ret;
}

// Eventually, this should replace the explicit fp_bool storage - that
// container is not automatically updated if the comb tree changes.  Doing
// it this way will result in either the current answer or the exposure of
// an out-of-date db_full_path.
int
db_fp_op(const struct db_full_path *pp,
	struct db_i *dbip,
	int depth)
{
    if (!pp || !dbip || depth < 0)
	return OP_NOP;

    int r_op = OP_UNION;
    for (size_t i = 1; i < pp->fp_len; i++) {
	if (depth && i + 1 > (size_t)depth)
	    break;
	struct directory *cdp = pp->fp_names[i-1];
	struct directory *dp = pp->fp_names[i];
	if (!cdp || !dp)
	    return OP_NOP;
	int c_op = OP_NOP;
	if (UNLIKELY(dbip->i->dbi_use_comb_instance_ids)) {
	    if (!_comb_instance_bool_op(&c_op, dbip, cdp, dp, pp->fp_cinst[i]))
		return OP_NOP;
	}
	if (c_op == OP_INTERSECT && r_op != OP_SUBTRACT)
	    r_op = OP_INTERSECT;
	if (c_op == OP_SUBTRACT)
	    r_op = OP_SUBTRACT;
    }

    return r_op;
}

// NOTE - this will probably wind up being expensive enough that we'll
// still want to track it through the draw tree walk - the point of this
// function is to a) let us get the information locally when we're NOT
// doing a tree walk and b) concisely and clearly outline ALL the rules
// for setting object color.
//
// See if we can just use the attributes - not sure if we need to crack
// the comb, but it's possible (particularly if attributes aren't synced)
void
db_full_path_color(
	struct bu_color *c,
	struct db_full_path *pathp,
	struct db_i *dbip)
{
    RT_CHECK_DBI(dbip);
    RT_CK_FULL_PATH(pathp);

    if (!c)
	return;

    // If nothing else is found, the color is set to the default
    unsigned char rgb_default[3] = {255, 0, 0};
    bu_color_from_rgb_chars(c, rgb_default);

    // Things we have to check for:
    //
    // 1. region_id attribute (only with region flag?) + db_mater_head table (see color_soltab)
    // 2. color attribute
    // 3. rgb attribute
    // 4. inherit attribute - if set, children don't override parent
    for (size_t i = 0; i < pathp->fp_len; i++) {
	int have_color = 0;
	struct bu_attribute_value_set c_avs;
	db5_get_attributes(dbip, &c_avs, pathp->fp_names[i]);

	// Inherit flag tells us whether this dp overrides its children
	int inherit = (BU_STR_EQUAL(bu_avs_get(&c_avs, "inherit"), "1")) ? 1 : 0;

	if (db_mater_head(dbip)) {
	    // TODO - if region_id is set but region flag isn't, do we still
	    // use db_mater_head to color?
	    int region_id = -1;
	    const char *region_id_val = bu_avs_get(&c_avs, "region_id");
	    if (region_id_val) {
		bu_arg_integer_from_str(NULL, (int *)(&region_id), region_id_val, 0);
	    } else if (pathp->fp_names[i]->d_flags & RT_DIR_REGION) {
		// If we have a region flag but no region_id, for color table
		// purposes treat the region_id as 0
		region_id = 0;
	    }
	    if (region_id >= 0) {
		// If we have both a region_id and an db_mater_head table, that is (?) highest precedence
		// for color?
		const struct mater *mp;
		for (mp = db_mater_head(dbip); mp != MATER_NULL; mp = mp->mt_forw) {
		    if (region_id > mp->mt_high || region_id < mp->mt_low) {
			continue;
		    }
		    unsigned char mt[3];
		    mt[0] = mp->mt_r;
		    mt[1] = mp->mt_g;
		    mt[2] = mp->mt_b;
		    bu_color_from_rgb_chars(c, mt);
		}
		// TODO - do we stop only if we have a color with inherit?
		if (have_color && inherit) {
		    // Inherit flag set, no point checking child nodes
		    bu_avs_free(&c_avs);
		    return;
		} else {
		    continue;
		}
	    }

	}

	// If we aren't overridden by region_id, check for locally set colors
	const char *color_val = bu_avs_get(&c_avs, "color");
	if (!color_val) {
	    color_val = bu_avs_get(&c_avs, "rgb");
	}
	if (color_val) {
	    bu_arg_color_from_argv((struct bu_color *)(c), 1, &color_val);
	    have_color = 1;
	}

	bu_avs_free(&c_avs);

	// If we have inherit (TODO - do we also have to have a non-default
	// color?), there's no point in checking children for more settings -
	// they will not override.
	if (have_color && inherit)
	    return;
    }

}

/** @} */
// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
